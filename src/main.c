
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "src/userInterface/userInterface.h"
#include "src/sd_card/sd_card.h"
#include "freertos/queue.h"
#include "freertos/FreeRTOS.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "src/dataStruct/dataStruct.h"
#include "driver/gpio.h"
#include "src/digitalInputs/digitalInputs.h"
#include "defines.h"
#include "src/ledsDriver/ledsDriver.h"
#include "src/digitalOutputs/digitalOutputs.h"
#include "src/auxFunc/auxFunc.h"
#include <string.h>


#define PREFIJO_MODEL "Model"
#define PREFIJO_COPY "Copy"
//#define MENSAJE_MODO_ERRORES "#01````\x0D"
#define MENSAJE_MODO_ERRORES "#01\x0D"
#define MENSAJE_MODO_READER "#00\x0D"
#define MENSAJE_DONE "Done"
#define MENSAJE_2 "#611\x0D"
#define MENSAJE_SALIR_MODO_CONFIG "#100````\x0D"

#define DESACTIVAR_XON_XOFF "#6140\x0D"


//Tramas con CRC 

#define MENSAJE_MODO_READER_CRC "#00\x0D"           //No importa si esta el modo crc activado o no
#define MENSAJE_RESET_CONFIGURACION_CRC "#366F````\x0D"   // misma trama, con el CRC ya calculado
#define MENSAJE_DONE_CRC "1Done 686C"   //No hace falta el /n porque solo se recive no se envia
#define DESACTIVAR_XON_XOFF_CRC "#6140````\x0D"

#define MENSAJE_RESET_CONFIGURACION "#66F\x0D"          // faltaba el '#'
#define MENSAJE_MODO_ERRORES_CRC    "#101````\x0D"
#define MENSAJE_GUARDAR_NVRAM       "#00\x0D"           // despues del 66F el lector esta en basico
#define MENSAJE_RESET_READER  "#63\x0D"   // Reset Reader: reenvia el sign-on y vuelve a modo datos

// Selector + envío
#define ENVIAR_ANTENA(msg)  do {                                           \
        const char *m_ = modo_crc_enabled ? msg##_CRC : msg;               \
        myWriteUart(UART_ANTENA, m_, strlen(m_));                          \
    } while(0)

//Si pongo 128 provoca un stackoverflow y no se porque
#define MAX_UART_BUFFER_SIZE 200         //Cantidad de bytes que lee la UART antena cada vez
//#define MAX_UART_BUFFER_SIZE 80


bool debugConsoleEnabled=false; 



/*
----------------------------Variables
*/

typedef enum : uint8_t {
    MSG_TYPE_TAG_NUEVO = 0x01,
    MSG_TYPE_ESTADO    = 0x02,
    MSG_TYPE_ALARMA    = 0x03,
    MSG_TYPE_CONFIG    = 0x04
} type_msg;

/*Maquina de estados para la configuracion de la antena*/
typedef enum : uint8_t {
    esperando_Model = 0x01,
    esperando_Copy    = 0x02,
    esperando_Done1 =0x03,
    esperando_Done2 =0x04,
    esperando_DoneCRC=0x05,
    esperando_Done3=0x06,    //Aca espero la confirmacion de que entre en modo reader
    esperando_Done_XON_XOFF=0x07,    //Espero la confirmacion de que se desactivo el XON/XOFF
    esperando_Done_Guardar =0x08,     // NUEVO: espero el Done del #00
    esperando_Done_ModoComando = 0x09,
    esperando_Done_SignOn = 0x0A
} state_antena;


// 2. Estructura del paquete
typedef struct {
    type_msg tipo;                      // 1 byte
    uint8_t datos[SIZE_PAYLOAD];      // 30 bytes de payload
} PaqueteMensaje_t;
//Cola de mensajes entre serialTask y TAGTask
QueueHandle_t xQueueMsg=NULL;
static uint16_t contador_TAGS_validos=0;

typedef enum : uint8_t {
    buscando = 0x01,
    mensaje    = 0x02
} state_uart;

/*
----------------------------Tareas
*/
void serialTask();
void TAGTask();
void TAGFileTask(void* pvParameters);
void userTask(void* pvParameters);
void digitalInputsTask(void* pvParameters);
void digitalOutputsTask(void* pvParameters);
void ledsDriverTask(void*pvParameters);
void transmitUartBridgeTASK(void* pvParameters);
void leerSensorInductivoTask(void* pvParameters);
void ledAntenaConfiguradaTask(void* pvParameters);
void watch_dog_serialTask(void* pvParameters);



/* ---- Agregar arriba en main.c (o en un .h) ---- */
typedef enum : uint8_t {
    MODO_ANTENA_DESCONOCIDO = 0,
    MODO_ANTENA_BASICO      = 1,
    MODO_ANTENA_ECP         = 2,
    MODO_ANTENA_FALLO       = 3
} modo_antena_t;

typedef enum : uint8_t {
    RESP_TIMEOUT = 0,
    RESP_DONE    = 1,
    RESP_ERROR   = 2
} resp_antena_t;


void serialTaskTest();
modo_antena_t detectarModo(void);

/*
---------------------------Funciones privadas 
*/

void initUartAntena();
void initUartBridge();
void timer_callback(void *arg);

bool checksum(uint8_t *datos, size_t len);
bool validarFormatoTrama(PaqueteMensaje_t* txPacket);
unsigned char configurarAntena();
bool TAGInit();
bool debugSequence();
void sendAck(uint8_t num_seq);
void sendNack(uint8_t num_seq);
void sendConfirmation(uint8_t num_seq, uint8_t confirmation_character);
bool procesarDatosTAG(const char *datos,
                   char *TAGProcesado,
                   size_t buffer_length,
                   char delimiter,
                   uint8_t num_bytes_to_extract);
void cargarArchivoConfiguracion();
void enviarTrama(const char *line);
int myReadUart(uart_port_t uart_num, void* buf, uint32_t length, TickType_t ticks_to_wait);
int myWriteUart(uart_port_t uart_num, const void* src, size_t size);
uint8_t buscarFinDeLinea(const uint8_t *data, uint8_t size, const char *fin);

uint16_t extractMiCrc(uint8_t* rx_buffer,uint8_t size);
void actualizarSensorInductivo();
void leerTramas(unsigned char init_done);
void analizarModoReset();
int resetearConfiguracionAntena();
esp_timer_handle_t timed_oneshot_timer;
esp_timer_create_args_t timed_oneshot_timer_args = {
    .callback = &timer_callback,
    .arg = NULL,
    .name = "oneshot_timer"
};





void app_main() {

    //Cambia el nivel de detalle de los mensajes impresos por la consola
    esp_log_level_set("*", ESP_LOG_NONE);


    initUartAntena();
    initUartBridge();




    ESP_LOGI("FIRMWARE", "Firmware version: %s", FIRMWARE_VERSION);
    //Primero necestio los pine sdigital habilitados porque los uso para ver si inicilizo la sd card o no

    //Escribo el registro en un modo indeterminado para que se sobreescriba luegos
    write_register(MODO_CRC_ENABLED,0xFF);
    write_register(ANTENA_INITIALIZED,0XFF);
    write_register(MODO_MUTE,0XFF);
    write_register(MODO_RESET,0XFF);
    write_register(MODO_CRC_ENABLED_SD,0xFF);
    write_register(WATCH_UART,0);//Incializo el flag del Watdog


    xTaskCreate(digitalInputsTask,"digitalTask",2*1024,NULL,1,NULL);


    //Aca ya inicilizo la sd y la configuracion de config.txt
    xTaskCreate(TAGFileTask,"TAGFileTask",2*8192,NULL,1,NULL);


    xTaskCreate(digitalOutputsTask,"DOTask",1024,NULL,1,NULL);
    //menu antes de que se terminene de inicializar el resto de las tareas
    xTaskCreate(ledsDriverTask,"userTask",2*2048,NULL,3,NULL);

    xTaskCreate(transmitUartBridgeTASK,"BRIDGETASK",2048,NULL,1,NULL);

    xTaskCreate(ledAntenaConfiguradaTask,"ledAntenaConfiguradaTask",1024,NULL,2,NULL);
    if(debugConsoleEnabled==true)
        xTaskCreate(userTask,"userTask",2*2048,NULL,3,NULL);


    //Espero 1 segundo hasta que se halla leido la SD, si no se llego a leer el modo MUTE no va a funcionar
    vTaskDelay(pdMS_TO_TICKS(1000));
    


    //Me quedo esperando a que se lea el archivo de configuracion
    while(read_register(MODO_MUTE)==0xFF){
        vTaskDelay(pdMS_TO_TICKS(1000));    
    }


    xTaskCreate(leerSensorInductivoTask,"leerSensorInductivo",1024,NULL,1,NULL);
    // 1. Crear la cola con espacio para 10 paquetes
    xQueueMsg = xQueueCreate(10, sizeof(PaqueteMensaje_t));

    if (xQueueMsg != NULL) {
        // 2. Crear las dos tareas
        //La tarea que lee la UART antena tiene mas prioridad que la que consume los TAGs recividos
        xTaskCreate(serialTaskTest,   "Task_Send", 2048*4, NULL, 2, NULL);
        xTaskCreate(TAGTask, "Task_Recv", 2048*4, NULL, 1, NULL);
    } else {
        write_register(SERIAL_TASK_STATE,1);
        write_register(TAGS_TASK_STATE,1);
        ESP_LOGE("MAIN", "Error al crear la cola de mensajes entre SerialTask y TAGTask.");
    }



    //Creo la tarea, para supervisar la UART
    xTaskCreate(watch_dog_serialTask,"watch",1024,NULL,3,NULL);//CON 512 NO fUNCIONA, PROBAR CON 1024



        //Si el usario envia la secuencia de debug enciendo los logs de errores
    if(debugSequence()==true){

        debugConsoleEnabled=true;
        write_register(FLAG_DEBUG_0,1);
        
        //esp_log_level_set("*", CONFIG_LOG_MAXIMUM_LEVEL_DEBUG);

        esp_log_level_set("*", ESP_LOG_VERBOSE);

    }


    while(1){

        //write_register(LEDRUN_STATE,read_register(LEDRUN_STATE)^0x01);
        vTaskDelay(pdMS_TO_TICKS(300));
    }
}


void watch_dog_serialTask(void* pvParameters){
    unsigned char st;
    
    while(1){
        vTaskDelay(pdMS_TO_TICKS(480000));//Que sean 15 minutos para que no se reinicie el sistema por un error de la UART
        if(read_register(WATCH_UART)==0){
            //ESP_LOGE("WATCHDOG","No se recibieron datos de la UART antena en 1 segundo, reiniciando el sistema");
            //Poner rapido el led de la UART
            //Hacer flush de la uart
            st = read_register(ANTENA_INITIALIZED);
            //aca
            uart_flush_input(UART_ANTENA);

            if(st==0x01)
            {
                write_register(ANTENA_INITIALIZED,0x02);
            }
        }else{
            write_register(WATCH_UART,0);
        }
        
    }
}


void TAGFileTask(void* pvParameters){

    write_register(SD_STATE,1);

    bool sd_in=false;

    while(1){
        
        switch(read_register(DI_CARD_DETECT)){

            //SD detectada
            case CARD_DETECTED:{
                if(read_register(SD_STATE)!=STATE_OK){
                    if(TAGInit()==true){
                        //Los registros se actualizan dentro de la funcion TAGInit
                        sd_in=true;
                    }
  

                }
            }break;

            case !CARD_DETECTED:{
                sd_in=false;
                write_register(SD_STATE,1);
                write_register(SD_FILE,1);
                write_register(MODO_INDUCTIVO_ENABLED,0);
            }break;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));

    }
 
}
bool TAGInit(){
    bool sd = false, file = false;

    if(sd_card_init() == 0) {
        sd = true;
        write_register(SD_STATE, STATE_OK);

    }

    if(sd == true){
        cargarArchivoConfiguracion();
        if(readTAGFile(TAG_FILE) == true){
            file = true;
            write_register(SD_FILE, STATE_OK);
        } else {
            write_register(SD_FILE, STATE_FAIL);
        }
    } else {
        write_register(SD_FILE, STATE_FAIL);
    }
    
    if(sd == true && file == true){
        write_register(SD_STATE, STATE_OK);
        if (read_register(FLAG_DEBUG_0) != 0) {
            ESP_LOGI("MAIN", "SD Inicializada correctamente.");
        }
        


        

        return true;
    } else {
        write_register(SD_STATE, STATE_FAIL); 
        return false;
    }
}

void leerTramas(unsigned char init_done){

    static uint8_t rx_buffer[MAX_UART_BUFFER_SIZE];
    static uint8_t aux=0;
    static bool reciviendo_datos=false;
    static bool carrier_return_received=false;
    static int len = 0;
    static bool init =true;
    static state_uart estado = buscando;

    static uint8_t nacks_counter =0;
    static uint8_t num_seq_impar=0;

    if(init_done==0x01)//Ya se inicializo el modo de error
    {
        init=false;//Me fijo si tengo que configurar la antena en un cierto modo( con CRC o sin CRC)
        //Pisa el valor de la SD
        write_register(MODO_CRC_ENABLED,1);
    }
//Sino, no tengo idea si esta o no activado el modo errores, sigo como siempre

    
    switch(estado){
        case buscando:{
            //Los ticks son cada 10ms en general, si poner un valor menor redondea a 0 y bloquea la tarea indefinidamente(WT)
            len = myReadUart(UART_ANTENA,rx_buffer,1,10);
            if(len==1 && rx_buffer[0]==START_CHARACTER){
                estado = mensaje;
            }

        }break;
        case mensaje:{
            //Leo hasta 220 bytes porque existen tags de 198.
            len = myReadUart(UART_ANTENA,rx_buffer,MAX_UART_BUFFER_SIZE,300);
            if(len>0){
                write_register(WATCH_UART,1);//Flag de WatchDog UART
                //Luego si el Led de Run no esta en uno, lo pongo en 1 para que se vea que esta recibiendo datos de la UART antena
                if(read_register(ANTENA_INITIALIZED)!=0x01)    
                    write_register(ANTENA_INITIALIZED,0x01);        
                    
                uint8_t size = buscarFinDeLinea(rx_buffer,len,"\r\n");
                if(size>3 && size<255){ 
                        //Si el num de seq es impar lo descarto
                    num_seq_impar = hexchar_to_val(rx_buffer[0])  & 0x01;   
                    //extraer crc y pisar con un /0
                    uint16_t mycrc = extractMiCrc(rx_buffer+size-4,4);
                    aux=rx_buffer[size-4];
                    rx_buffer[size-4]=0;
                    uint16_t crc = calccrc(rx_buffer); 
                    rx_buffer[size-4]=aux;
                    ESP_LOGI("CRC mycrc", "CRC: 0x%04X", mycrc);
                    ESP_LOGI("CRC crc", "CRC: 0x%04X", crc);    
                    if(init==true){//Me fijo si tengo que configurar la antena en un cierto modo( con CRC o sin CRC)
                        if((rx_buffer[0]=='0' )){
                            //Pisa el valor de la SD
                                write_register(MODO_CRC_ENABLED,1);
                                ESP_LOGI("Autoconfig","Entre en modo CRC automatico");
                        }
                        init=false;
                    }
                    if(read_register(MODO_CRC_ENABLED)==0){
                        //Si no estoy en modo CRC deberia enviar la trama sin el CRC(ultimos 4 bytes)
                        rx_buffer[size-4]=0;
                        enviarTrama(rx_buffer);
                    }else if(crc == mycrc && num_seq_impar == 0){//Estoy en modo CRC
                        sendConfirmation(rx_buffer[0],ACK_SEQUENCE );
                        enviarTrama(rx_buffer);
                        nacks_counter=0;
                    }else if( num_seq_impar == 0 ){
                        if(nacks_counter > 5){
                            sendConfirmation(rx_buffer[0],ACK_SEQUENCE );
                            enviarTrama(rx_buffer);
                            nacks_counter =0;
                        }else{
                            sendConfirmation(rx_buffer[0],NACK_SEQUENCE );
                            nacks_counter++;
                        }
                    }
                }
            }
            estado=buscando;
        }break;
    }


}

void serialTask(void *pvParameters) {

    unsigned char init_state = 0xFF;


    ESP_LOGI("SerialTask","Start");


    analizarModoReset();

    for(;;){
        if(read_register(MODO_CRC_ENABLED)!=0XFF){
            if(read_register(MODO_CRC_ENABLED)==1){
                ESP_LOGI("Entrando a menu config","");
                //Si  configurarAntena devuelve 0 es que sigue procesando datos
                write_register(ANTENA_INITIALIZED,0x02);
                for(;;){
                        init_state = configurarAntena();
                        if(init_state!=0)
                            break;
                    }    
            }
            break;
        }else{
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }


    ESP_LOGI("SerialTask","Fin");

    //Si sali del bucle de configuracion inicializo el registro correspondiente
    write_register(ANTENA_INITIALIZED,0x01);


    for(;;){
        leerTramas(init_state);
    }




}


void analizarModoReset(void){

    for(;;){
        if(read_register(MODO_RESET)!=0xFF){

            if(read_register(MODO_RESET)==1){
                ESP_LOGI("Modo Reset","Se reiniciando la configuracion de la antena");
                write_register(MODO_RESET_ESTADO,0x01);//Comenze el reset de la configuracion de la antena

                int state;
                for(;;){
                    state = resetearConfiguracionAntena();
                    if(state!=0) break;
                }
                if(state==1) write_register(MODO_RESET_ESTADO,0x02);
                else         write_register(MODO_RESET_ESTADO,0x03);

                //Dejo colgada la tarea hasta reiniciar el sistema
                while(true){
                    vTaskDelay(pdMS_TO_TICKS(1000));
                }
            }


            return;
        }

        vTaskDelay(pdMS_TO_TICKS(200));
    }

}


#define T_TIMEOUT_SIGNON_US    2000000   // 2 s sin Model -> asumo basico
#define MAX_REINTENTOS_SIGNON  3
#define T_TIMEOUT_CMD_US       2000000   // 2 s sin Done -> reenvio el ultimo comando
#define MAX_REENVIOS_CMD       3

static const char *reset_ultimo_cmd = NULL;
static int64_t     reset_t_cmd      = 0;
static uint8_t     reset_reenvios   = 0;

// Envia un comando a la antena y lo guarda para poder reenviarlo por timeout
static void enviarCmdReset(const char *cmd){
    reset_ultimo_cmd = cmd;
    reset_t_cmd      = esp_timer_get_time();
    reset_reenvios   = 0;
    myWriteUart(UART_ANTENA, cmd, strlen(cmd));
}
// Igual que ENVIAR_ANTENA pero guardando el comando para el reenvio
#define ENVIAR_ANTENA_RESET(msg)  enviarCmdReset(modo_crc_enabled ? msg##_CRC : msg)


int resetearConfiguracionAntena(){

    static uint8_t rx_buffer[MAX_UART_BUFFER_SIZE];
    static uint8_t aux=0;
    static int len = 0;
    static bool init =true;
    static state_uart estado = buscando;
    static state_antena configuracion = esperando_Model;
    static uint8_t nacks_counter =0;
    static uint8_t num_seq_impar=0;
    static uint8_t resto[MAX_UART_BUFFER_SIZE];
    static int resto_len = 0;   // bytes sobrantes de la lectura anterior
    static int pre_len = 0;     // bytes ya cargados en rx_buffer desde 'resto'
    static bool modo_crc_enabled = false;
    static int64_t t_inicio = 0;
    static uint8_t reintentos_signon = 0;

    // Timeout de sign-on: en ECP el lector reenvia el sign-on hasta recibir ACK (manual 6-6),
    // asi que si no llega el Model, el lector esta en basico. Un "#01\r" sin CRC en ECP se
    // descarta sin respuesta (manual 6-13), por lo que enviarlo no tiene efecto colateral.
    if(t_inicio == 0) t_inicio = esp_timer_get_time();
    if((configuracion == esperando_Model || configuracion == esperando_Done_SignOn) &&
       (esp_timer_get_time() - t_inicio) > T_TIMEOUT_SIGNON_US){
        if(reintentos_signon >= MAX_REINTENTOS_SIGNON){
            ESP_LOGE("Reset", "La antena no envia sign-on");
            return -2;
        }
        reintentos_signon++;
        init = false;
        modo_crc_enabled = false;                   // sin sign-on => basico
        myWriteUart(UART_ANTENA, MENSAJE_MODO_ERRORES, strlen(MENSAJE_MODO_ERRORES)); // "#01\r"
        ESP_LOGI("Reset", "Timeout sign-on, envio #01 y luego #63");
        configuracion = esperando_Done_SignOn;
        t_inicio = esp_timer_get_time();
    }

    // Timeout de respuesta: si no llego el Done del ultimo comando, lo reenvio tal cual
    if((configuracion == esperando_Done1 || configuracion == esperando_Done2 ||
        configuracion == esperando_Done_ModoComando || configuracion == esperando_Done_XON_XOFF ||
        configuracion == esperando_Done_Guardar) && reset_ultimo_cmd != NULL &&
       (esp_timer_get_time() - reset_t_cmd) > T_TIMEOUT_CMD_US){
        if(reset_reenvios >= MAX_REENVIOS_CMD){
            ESP_LOGE("Reset", "Sin respuesta a %s en estado %d", reset_ultimo_cmd, configuracion);
            return -3;
        }
        reset_reenvios++;
        reset_t_cmd = esp_timer_get_time();
        myWriteUart(UART_ANTENA, reset_ultimo_cmd, strlen(reset_ultimo_cmd));
        ESP_LOGI("Reset", "Timeout, reenvio (%d) en estado %d", reset_reenvios, configuracion);
    }

    switch(estado){
        case buscando:{
            if(resto_len > 0){
                int i = 0;
                while(i < resto_len && resto[i] != START_CHARACTER) i++;
                if(i < resto_len){
                    pre_len = resto_len - i - 1;
                    memcpy(rx_buffer, &resto[i+1], pre_len);
                    resto_len = 0;
                    estado = mensaje;
                    break;
                }
                resto_len = 0;
            }
            len = myReadUart(UART_ANTENA,rx_buffer,1,10);
            if(len==1 && rx_buffer[0]==START_CHARACTER){
                estado = mensaje;
            }
        }break;

        case mensaje:{
            int n = myReadUart(UART_ANTENA, rx_buffer + pre_len,
                               MAX_UART_BUFFER_SIZE - pre_len - 1, 300);   // -1: lugar para el '\0'
            len = (n > 0) ? pre_len + n : pre_len;
            pre_len = 0;
            if(len>0){

                // CAMBIO: todas las respuestas del lector terminan en CR LF (manual 6-6 y 6-10)
                uint8_t size = buscarFinDeLinea(rx_buffer, len, "\r\n");
                if(size>1 && size<255){

                    int fin = size + 2;
                    if(len > fin){
                        resto_len = len - fin;
                        memcpy(resto, rx_buffer + fin, resto_len);
                    }

                    rx_buffer[size] = 0;

                    if(init==true){
                        if(rx_buffer[0]=='0' && rx_buffer[1]=='M'){
                            modo_crc_enabled = true;
                        }
                        init=false;
                    }

                    // Autodeteccion de ECP: una trama con secuencia PAR y CRC valido es un mensaje
                    // asincrono ECP (ej. el sign-on "#0Model...C75E" reenviado porque nadie lo ACKeo).
                    // Solo antes de mandar el 66F: despues el lector queda en basico.
                    if(!modo_crc_enabled && size > 4 &&
                       (configuracion == esperando_Model || configuracion == esperando_Copy ||
                        configuracion == esperando_Done_SignOn)){
                        char c0 = rx_buffer[0];
                        bool hex = (c0 >= '0' && c0 <= '9') || (c0 >= 'A' && c0 <= 'F');
                        if(hex && (hexchar_to_val(c0) & 0x01) == 0){
                            uint16_t crc_rx = extractMiCrc(rx_buffer + size - 4, 4);
                            uint8_t a = rx_buffer[size-4];
                            rx_buffer[size-4] = 0;
                            uint16_t crc_calc = calccrc(rx_buffer);
                            rx_buffer[size-4] = a;
                            if(crc_rx == crc_calc){
                                modo_crc_enabled = true;
                                if(configuracion == esperando_Done_SignOn)
                                    configuracion = esperando_Model;   // abandono la recuperacion basica
                                t_inicio = esp_timer_get_time();
                                ESP_LOGI("Reset", "Trama ECP detectada, paso a modo CRC");
                            }
                        }
                    }

                    // Si el lector contesta Error a un comando, salgo con -1.
                    // Va antes del chequeo de CRC: en ECP "#<seq>Error" viene SIN CRC (manual 6-11).
                    // No aplica en Model/Copy: ahi pueden llegar asincronos tipo "Error06".
                    if (configuracion != esperando_Model && configuracion != esperando_Copy &&
                        strstr((const char*)rx_buffer, "Error") != NULL) {
                        ESP_LOGE("Reset", "Error en estado %d: [%s]", configuracion, rx_buffer);
                        return -1;
                    }

                    bool procesar = true;
                    if(modo_crc_enabled){
                        procesar = false;
                        if(size > 4){
                            num_seq_impar = hexchar_to_val(rx_buffer[0]) & 0x01;
                            uint16_t mycrc = extractMiCrc(rx_buffer + size - 4, 4);
                            aux = rx_buffer[size-4];
                            rx_buffer[size-4] = 0;
                            uint16_t crc = calccrc(rx_buffer);
                            rx_buffer[size-4] = aux;

                            if(num_seq_impar == 1){
                                // CAMBIO: respuesta a un comando del host (lleva NUESTRA secuencia impar).
                                // Se procesa si el CRC es correcto y NO se ACKea (manual 6-8).
                                if(crc == mycrc){
                                    procesar = true;
                                }
                            }else if(crc == mycrc){
                                sendConfirmation(rx_buffer[0], ACK_SEQUENCE);
                                nacks_counter = 0;
                                procesar = true;
                            }else{
                                if(nacks_counter > 5){
                                    sendConfirmation(rx_buffer[0], ACK_SEQUENCE);
                                    nacks_counter = 0;
                                    procesar = true;
                                }else{
                                    sendConfirmation(rx_buffer[0], NACK_SEQUENCE);
                                    nacks_counter++;
                                }
                            }

                            if(procesar){
                                rx_buffer[size-4] = 0;                      // saco el CRC
                                memmove(rx_buffer, rx_buffer + 1, size-4);  // saco el nro de secuencia
                            }
                        }
                    }

                    // CAMBIO: "Done" se busca en cualquier posicion de la linea. Cubre:
                    //  - "Done "        (basico)
                    //  - "3Done 8504"   (respuesta ECP al 66F leida con modo_crc_enabled=false)
                    //  - "6140\r#Done " (eco del comando en basico + respuesta)
                    bool es_done = (strstr((const char*)rx_buffer, MENSAJE_DONE) != NULL);

                    if(procesar){
                        switch(configuracion){
                            case esperando_Model:{
                                // strstr: en basico, tras #63, llega el eco "63\r#Model E4..."
                                if (strstr((const char*)rx_buffer, PREFIJO_MODEL) != NULL) {
                                    configuracion=esperando_Copy;
                                    ESP_LOGI("Reset", "Esperando copy");
                                }
                            }break;
                            case esperando_Copy:{
                                if (strstr((const char*)rx_buffer, PREFIJO_COPY) != NULL) {
                                    ENVIAR_ANTENA_RESET(MENSAJE_MODO_ERRORES);  // #01 o #101````
                                    ESP_LOGI("Reset", "Esperando Done de #01");
                                    configuracion=esperando_Done1;
                                }
                            }break;
                            case esperando_Done_SignOn:{             // Done del #01 -> pido sign-on
                                if (es_done) {
                                    myWriteUart(UART_ANTENA, MENSAJE_RESET_READER, strlen(MENSAJE_RESET_READER)); // "#63\r"
                                    ESP_LOGI("Reset", "Esperando sign-on tras #63");
                                    configuracion = esperando_Model;
                                    t_inicio = esp_timer_get_time();    // nuevo plazo para el Model
                                }
                            }break;
                            case esperando_Done1:{
                                if (es_done) {
                                    ENVIAR_ANTENA_RESET(MENSAJE_RESET_CONFIGURACION); // #66F o #366F````
                                    modo_crc_enabled = false;                   // tras 66F: basico (tabla 8-2)
                                    ESP_LOGI("Reset", "Esperando Done de #66F");
                                    configuracion=esperando_Done2;
                                }
                            }break;
                            case esperando_Done2:{                       // Done del 66F
                                if (es_done) {
                                    // 66F deja el lector en modo datos (tabla 8-2): vuelvo a modo comando
                                    ENVIAR_ANTENA_RESET(MENSAJE_MODO_ERRORES); // modo_crc_enabled=false -> "#01\r"
                                    ESP_LOGI("Reset", "Esperando Done de #01 (post 66F)");
                                    configuracion=esperando_Done_ModoComando;
                                }
                            }break;
                            case esperando_Done_ModoComando:{
                                if (es_done) {
                                    ENVIAR_ANTENA_RESET(DESACTIVAR_XON_XOFF);  // "#6140\r"
                                    ESP_LOGI("Reset", "Esperando Done de #6140");
                                    configuracion=esperando_Done_XON_XOFF;
                                }
                            }break;
                            case esperando_Done_XON_XOFF:{
                                if (es_done) {
                                    // CAMBIO: #00 guarda en NVRAM y vuelve a modo datos (manual 7-5)
                                    enviarCmdReset(MENSAJE_GUARDAR_NVRAM);
                                    ESP_LOGI("Reset", "Esperando Done de #00");
                                    configuracion=esperando_Done_Guardar;
                                }
                            }break;
                            case esperando_Done_Guardar:{
                                if (es_done) {
                                    ESP_LOGI("Reset", "Reset de fabrica terminado");
                                    return 1;
                                }
                            }break;
                            default: break;
                        }
                    }
                }
            }
            estado=buscando;
        }break;
    }

    return 0;
}
uint16_t extractMiCrc(uint8_t* rx_buffer,uint8_t size){

    uint16_t crc_buffer;
    uint16_t var[4];
    unsigned char i;
    if(rx_buffer==NULL)
        return 0;
    for(i=0;i<4;i++)
        var[i]=hexchar_to_val(rx_buffer[i]);
    //onvierto con shift, los chars
    var[0]=(var[0]<<12);
    var[1]=(var[1]<<8);
    var[2]=(var[2]<<4);
    crc_buffer=(var[0]|var[1]|var[2]|var[3]);          
    return crc_buffer;
}
// -----------------------------------------------------------------
// TASK 2: Receptora
// -----------------------------------------------------------------
void TAGTask(void *pvParameters) {
    PaqueteMensaje_t rxPacket;

    ESP_ERROR_CHECK(esp_timer_create(&timed_oneshot_timer_args, &timed_oneshot_timer));

    char TAGProcesado[SIZE_PAYLOAD];
    for (;;) {


        if (xQueueReceive(xQueueMsg, &rxPacket, portMAX_DELAY) == pdPASS) {
            rxPacket.datos[SIZE_PAYLOAD - 1] = '\0';
            if(read_register(FLAG_DEBUG_0)!=0)
                ESP_LOGI("TAGTask", "Mensaje recibido -> Tipo: 0x%02X | Datos: %s", rxPacket.tipo, rxPacket.datos);


            //Proceso el mensaje recibido
            if(procesarDatosTAG((const char*)rxPacket.datos,
                   TAGProcesado,
                   SIZE_PAYLOAD,
                   CHAR_DELIMITER,
                   BYTES_BEFORE_DELIMITTER)!=true)
            {
                if(read_register(FLAG_DEBUG_0)!=0)
                    ESP_LOGI("TAGTask", "Error al procesar TAG: %s", TAGProcesado);
            }else{
                  
                if(read_register(FLAG_DEBUG_0)!=0)
                    ESP_LOGI("TAGTask", "Se procesó TAG correctamente: %s", TAGProcesado);

                if (buscarTAG(TAGProcesado)) {

                    write_register(TRAMBUS_COUNTER, read_register(TRAMBUS_COUNTER) + 1);
                    if (esp_timer_is_active(timed_oneshot_timer)!=0) {
                        contador_TAGS_validos++;
                    } else {
                        contador_TAGS_validos = 1;

                        write_register(DO_1_STATE,1);
                        write_register(TRAMBUS_DETECTADO,1);
                        ESP_ERROR_CHECK(
                            esp_timer_start_once(
                                timed_oneshot_timer,
                                T_DEMANDA_TRAMBUS_VALIDO
                            )
                        );
                    }

                    if(read_register(FLAG_DEBUG_0)!=0){
                        ESP_LOGI("TAGTask", "----TAG TRAMBUS VALIDO----");
                    }
                }else{
                    if(read_register(FLAG_DEBUG_0)!=0)
                        ESP_LOGI("TAGTask", "----TAG TRAMBUS INVALIDO----");

                }
            }
        }
    }
}


void initUartAntena(){


    // =========================
    // UART (Antena)
    // =========================
    uart_config_t uart_config2 = (uart_config_t){
        .baud_rate = UART_ANTENA_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0

    };
    uart_param_config(UART_ANTENA, &uart_config2);

    // ** ASIGNAR LOS PINES DEFINIDOS EN DEFINES.H **
    uart_set_pin(
        UART_ANTENA,
        UART_ANTENA_TX,     //TX
        UART_ANTENA_RX,     //RX
        UART_PIN_NO_CHANGE, // RTS → sin usar
        UART_PIN_NO_CHANGE  // CTS → sin usar
    );

    esp_err_t err= uart_driver_install(UART_ANTENA, UART_ANTENA_BUFFER, 2*256, 0, NULL, 0);

    if(err!=ESP_OK){
        write_register(SERIAL_TASK_STATE,1);
        ESP_LOGE("SerialTask", "Fallo al iniciar la UART antena");
        return;
    }



}




void userTask(void* pvParameters){


    if(userInterfaceInit()!=true){
        write_register(USER_INTERFACE_STATE,1);
        ESP_LOGE("userTask", "Error al inicializar la interfaz de usuario.");
    }



    for(;;){
        userInterfaceUpdate();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}


void timer_callback(void *arg){
    if (contador_TAGS_validos > 0) {
        contador_TAGS_validos--;
        if(read_register(FLAG_DEBUG_0)!=0)ESP_LOGE("callback timer", "TRAMBUS DETECTADO FIN");

        // Si aún quedan TAGs pendientes por procesar:
        if (contador_TAGS_validos > 0) {

            // Re disparo el timer para volver a contar 
            ESP_ERROR_CHECK(
                esp_timer_start_once(timed_oneshot_timer, T_DEMANDA_TRAMBUS_VALIDO)
            );
        } else {
            //Si no quedan tags validos dejo de contar y apago la salida.
            write_register(DO_1_STATE,0);
            
            write_register(TRAMBUS_DETECTADO,0);

        }
    }
}



void digitalInputsTask(void* pvParameters){

    digitalInputsInit();

    for(;;){

        digitalInputsUpdate();

        vTaskDelay(pdMS_TO_TICKS(100));

    }

}
/*
Envia un mensaje de confirmacion( NACK / ACK ) segun el caracter enviado como confirmation_caracter
*/

void sendConfirmation(uint8_t num_seq, uint8_t confirmation_character) {
    uint8_t buffer[8];
    // Calculo el crc
    buffer[0]='#';
    buffer[1] = num_seq;
    buffer[2] = confirmation_character;
    buffer[3] =0x60;
    buffer[4] =0x60;
    buffer[5] =0x60;
    buffer[6] =0x60;
/*

    uint16_t crc = calccrc(buffer); // CRC calculado sobre seq + confirmation_character
    buffer[3] = val_to_hexchar(crc >> 12);  // bits 15..12
    buffer[4] = val_to_hexchar(crc >> 8);   // bits 11..8
    buffer[5] = val_to_hexchar(crc >> 4);   // bits 7..4
    buffer[6] = val_to_hexchar(crc);        // bits 3..0
*/
    buffer[7] =0x0D;


   // buffer[2] = 0;
    /*uint16_t crc = calccrc(buffer); // CRC calculado sobre seq + confirmation_character
    // Construyo la trama
    uint8_t tx_frame[6];
    tx_frame[0] = START_CHARACTER;
    tx_frame[1] = num_seq;
    tx_frame[2] = confirmation_character;
    tx_frame[3] = crc >> 8;   // Byte alto del CRC
    tx_frame[4] = crc & 0xFF; // Byte bajo del CRC*/
   // tx_frame[5] = '\r'; 
   if(num_seq=='0' || num_seq=='2'|| num_seq=='4'|| num_seq=='6'|| num_seq=='8'|| num_seq=='A'|| num_seq=='C'|| num_seq=='E')
   {
        uart_write_bytes(UART_BRIDGE, (const char*)buffer, 8);
        uart_write_bytes(UART_ANTENA, (const char*)buffer, 8);
        uart_write_bytes(UART_DEBUG,  (const char*)buffer, 8);
    }
}






unsigned char configurarAntena(){


    static uint8_t rx_buffer[MAX_UART_BUFFER_SIZE];
    static uint8_t aux=0;
    static bool reciviendo_datos=false;
    static bool carrier_return_received=false;
    static int len = 0;
    static bool init =true;
    static state_uart estado = buscando;
    static state_antena configuracion = esperando_Model;
    static uint8_t nacks_counter =0;
    static uint8_t num_seq_impar=0;
    static uint16_t contador_timeout=0;
    static uint8_t resto[MAX_UART_BUFFER_SIZE];
    static int resto_len = 0;   // bytes sobrantes de la lectura anterior
    static int pre_len = 0;     // bytes ya cargados en rx_buffer desde 'resto'
    static bool contador_vencido=false;
    static uint16_t contador_reenvio=0;

    
    switch(estado){
        case buscando:{
            if(resto_len > 0){
                // Busco el '#' dentro de lo sobrante
                int i = 0;
                while(i < resto_len && resto[i] != START_CHARACTER) i++;
                if(i < resto_len){
                    pre_len = resto_len - i - 1;           // datos posteriores al '#'
                    memcpy(rx_buffer, &resto[i+1], pre_len);
                    resto_len = 0;
                    estado = mensaje;
                    break;                                 // no leo la UART este ciclo
                }
                resto_len = 0;                             // sin '#': descarto
            }
            len = myReadUart(UART_ANTENA,rx_buffer,1,10);
            if(len==1 && rx_buffer[0]==START_CHARACTER){
                estado = mensaje;
            }else if(contador_vencido!=true){
                contador_timeout++;
                if(contador_timeout>300){//Ejecuto el cambio de estado forzado una sola vez
                    contador_timeout=0;
                    myWriteUart(UART_ANTENA, MENSAJE_MODO_ERRORES, strlen(MENSAJE_MODO_ERRORES));
                    ESP_LOGI("Configurando", "Vencio el timeout, envie modo read y quedo en esperando done3"); 
                    configuracion=esperando_Done3;
                    contador_vencido=true;
                    init=false;

                }
            }

        }break;
            case mensaje:{
                int n = myReadUart(UART_ANTENA, rx_buffer + pre_len,
                                MAX_UART_BUFFER_SIZE - pre_len, 300);
                len = (n > 0) ? pre_len + n : pre_len;
                pre_len = 0;
                if(len>0){
                
                bool es_estado_done = (configuracion == esperando_Done1 ||
                                    configuracion == esperando_Done2 ||
                                    configuracion == esperando_DoneCRC);

                uint8_t size = buscarFinDeLinea(rx_buffer, len, es_estado_done ? "\r\n" : "\r");
                    if(size>1 && size<255){

                        // Guardo lo que venga después del terminador para el próximo ciclo
                        int fin = size + (es_estado_done ? 2 : 1);
                        if(len > fin){
                            resto_len = len - fin;
                            memcpy(resto, rx_buffer + fin, resto_len);
                        }

                        rx_buffer[size] = 0;
                        if(init==true || configuracion == esperando_Done3){//Me fijo si tengo que configurar la antena en un cierto modo( con CRC o sin CRC)
                            if((rx_buffer[0]=='0' && rx_buffer[1]=='M')){
                                //Pisa el valor de la SD
                                    write_register(MODO_CRC_ENABLED,1);
                                    sendConfirmation(rx_buffer[0], ACK_SEQUENCE);
                                    ESP_LOGI("Configuracion","La antena ya estaba en modo CRC");
                                    return 1;
                            }
                            init=false;
                            //La antena ya esta configurada
                            
                        }

                    switch(configuracion){
                        case esperando_Model:{
                            
                            //if(timeout_on!=true) start_timeout(configuracion);
                            if (strncmp((const char*)rx_buffer, PREFIJO_MODEL, sizeof(PREFIJO_MODEL) - 1) == 0) {
                                configuracion=esperando_Copy;
                                ESP_LOGI("Configurando", "Esperando copy");  
                                contador_reenvio=0; 
                                //timeout_on=false;
                                //stop_timeout();
                            }
                        }break;
                        case esperando_Copy:{
                            ESP_LOGI("Configuracion", "entre a copy"); 
                            if (strncmp((const char*)rx_buffer, PREFIJO_COPY, sizeof(PREFIJO_COPY) - 1) == 0) {
                                myWriteUart(UART_ANTENA, MENSAJE_MODO_ERRORES, strlen(MENSAJE_MODO_ERRORES));
                                ESP_LOGI("Configurando", "Esperando done1"); 
                                configuracion=esperando_Done1;
                                contador_reenvio=0;
                            }
                        }break;
                        case esperando_Done1:{
                            if (strncmp((const char*)rx_buffer, MENSAJE_DONE, sizeof(MENSAJE_DONE) - 1) == 0) {
                                myWriteUart(UART_ANTENA, DESACTIVAR_XON_XOFF, strlen(DESACTIVAR_XON_XOFF));
                                ESP_LOGI("Configurando", "Esperando done XON/XOFF"); 
                                configuracion=esperando_Done_XON_XOFF;
                                contador_reenvio=0;
                            }

                        }break;


                        case esperando_Done_XON_XOFF:{
                            if (strncmp((const char*)rx_buffer, MENSAJE_DONE, sizeof(MENSAJE_DONE) - 1) == 0) {
                                myWriteUart(UART_ANTENA, MENSAJE_2, strlen(MENSAJE_2));
                                ESP_LOGI("Configurando", "Esperando done2(SALIENDO DE MODO COMANDO)"); 
                                configuracion=esperando_Done2;
                                contador_reenvio=0;
                            }

                        }break;
                        case esperando_Done2:{
                            if (strncmp((const char*)rx_buffer, MENSAJE_DONE, sizeof(MENSAJE_DONE) - 1) == 0) {
                                myWriteUart(UART_ANTENA, MENSAJE_SALIR_MODO_CONFIG, strlen(MENSAJE_SALIR_MODO_CONFIG));
                                ESP_LOGI("Configurando", "Esperando doneCRC"); 
                                configuracion=esperando_DoneCRC;
                                contador_reenvio=0;
                            }

                        }break;
                        case esperando_DoneCRC:{
                            if (strncmp((const char*)rx_buffer, MENSAJE_DONE_CRC, sizeof(MENSAJE_DONE_CRC) - 1) == 0) {
                                ESP_LOGI("Configurando", "terminada"); 
                                contador_reenvio=0;//No hace falta pero lo pongo por las dudas
                                return 1;
                            }
                        }break;

                        case esperando_Done3:{
                            if (strncmp((const char*)rx_buffer, MENSAJE_DONE, sizeof(MENSAJE_DONE) - 1) == 0) {
                                myWriteUart(UART_ANTENA, MENSAJE_MODO_ERRORES, strlen(MENSAJE_MODO_ERRORES));
                                ESP_LOGI("Configurando", "Esperando done1 desde done3"); 
                                configuracion=esperando_Done1;
                                contador_reenvio=0;
                            }
                        }
                    }
                }
            
            }
            estado=buscando;
        }break;
    }

    contador_reenvio++;
    if(contador_reenvio>300){//Espero 300*tiempo de espera de la UART(=10ms)
        contador_reenvio=0;
        switch(configuracion){
            case esperando_Done3:{
                myWriteUart(UART_ANTENA, MENSAJE_MODO_ERRORES, strlen(MENSAJE_MODO_ERRORES));
                ESP_LOGI("Configurando", "Vencio el timeout, reenvie mensaje"); 

            }break;
        }

    }

    return 0;
}

int myWriteUart(uart_port_t uart_num, const void* src, size_t size){


    uart_write_bytes(UART_BRIDGE, src, size);
    uart_write_bytes(UART_DEBUG, src, size);
    return uart_write_bytes(UART_ANTENA, src, size);
}


void digitalOutputsTask(void* pvParameters){


    if(digitalOutputsInit()==true){
        write_register(DIGITAL_OUTPUTS_STATE,STATE_OK);
    }else{
        write_register(DIGITAL_OUTPUTS_STATE,STATE_FAIL);
    }

    for(;;){
        if(read_register(DIGITAL_OUTPUTS_STATE)==STATE_OK)
            digitalOutputsUpdate();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}



bool debugSequence() {
    initUart();
    
    int escCount = 0;
    int64_t start = esp_timer_get_time();

    while ((esp_timer_get_time() - start) < ESC_TIMEOUT_US) {
        char c = readUserChar();
        if (c == ESC_CHAR) {
            escCount++;
            if (escCount >= ESC_REQUIRED) {
                return true;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10)); 
    }

    return false;
}


void ledsDriverTask(void*pvParameters){

    if(ledsDriverInit()==true){
        write_register(LEDS_DRIVER_STATE,STATE_OK);
    }else{
        write_register(LEDS_DRIVER_STATE,STATE_FAIL);

    }

    for(;;){
        if(read_register(LEDS_DRIVER_STATE)==STATE_OK)
            ledsDriverUpdate();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}


void initUartBridge(){

    
    // =========================
    // UART (Bridge)
    // =========================
    uart_config_t uart_config3 = (uart_config_t){
        .baud_rate = UART_BRIDGE_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0

    };
    uart_param_config(UART_BRIDGE, &uart_config3);

    //Asigno pines
    uart_set_pin(
        UART_BRIDGE,
        UART_BRIDGE_TX,     //TX
        UART_BRIDGE_RX,     //RX
        UART_PIN_NO_CHANGE, // RTS → sin usar
        UART_PIN_NO_CHANGE  // CTS → sin usar
    );

    esp_err_t err= uart_driver_install(UART_BRIDGE, UART_BRIDGE_BUFFER, 2048, 0, NULL, 0);

    if(err!=ESP_OK){
        write_register(SERIAL_TASK_STATE,2);
        ESP_LOGE("SerialTask", "Fallo al iniciar la UART bridge");
        return;
    }


}



bool procesarDatosTAG(const char *datos,
                      char *TAGProcesado,
                      size_t buffer_length,
                      char delimiter,
                      uint8_t num_bytes_to_extract)
{
    if (datos == NULL || TAGProcesado == NULL || buffer_length == 0) {
        return false;
    }

    TAGProcesado[0] = '\0';                      // salida definida ante cualquier fallo

    if (datos[0] == '\0' || delimiter == '\0') {
        return false;
    }
    datos++;                                     // salteo el caracter de inicio

    // Posición del delimitador (o fin de cadena)
    size_t pos = 0;
    while (datos[pos] != '\0' && datos[pos] != delimiter) {
        pos++;
    }

    if (read_register(FLAG_DEBUG_0) != 0) {
        ESP_LOGI("TAGTask", "pos=%u delim=0x%02X pedidos=%u buf=%u",
                 (unsigned)pos, (unsigned char)delimiter,
                 (unsigned)num_bytes_to_extract, (unsigned)buffer_length);
    }

    // Condiciones para que la extracción sea válida
    if (datos[pos] != delimiter) return false;                    // no hay delimitador
    if (pos < num_bytes_to_extract) return false;                 // faltan caracteres previos
    if ((size_t)num_bytes_to_extract > buffer_length - 1) return false;  // no entra en el buffer

    const size_t n = num_bytes_to_extract;

    // Copio los N caracteres inmediatamente anteriores al delimitador
    memcpy(TAGProcesado, datos + pos - n, n);
    TAGProcesado[n] = '\0';

#ifdef SALTEAR_0_INICIALES
    // "000011223344" -> "11223344" (si es todo ceros deja un solo '0')
    size_t skip = strspn(TAGProcesado, "0");
    if (skip == n && n > 0) {
        skip = n - 1;
    }
    if (skip > 0) {
        memmove(TAGProcesado, TAGProcesado + skip, n - skip + 1);
    }
#endif

    return true;
}

void cargarArchivoConfiguracion(){

    int state = buscarConfiguracion("CONFIG.TXT", "MODO_INDUCTIVO");
    if(state>0){
        write_register(MODO_INDUCTIVO_ENABLED,1);
        ESP_LOGI("MAIN", "MODO INDUCTIVO HABILITADO");
    }else{
        write_register(MODO_INDUCTIVO_ENABLED,0);
        ESP_LOGI("MAIN", "MODO INDUCTIVO DESHABILITADO");
    }


    int crc_state = buscarConfiguracion("CONFIG.TXT", "MODO_CRC");
    if(crc_state>0){
        write_register(MODO_CRC_ENABLED_SD,1);
        ESP_LOGI("MAIN", "MODO CRC HABILITADO");
    }else{
        write_register(MODO_CRC_ENABLED_SD,0);
        ESP_LOGI("MAIN", "MODO CRC DESHABILITADO");
    }

    int mute_state = buscarConfiguracion("CONFIG.TXT", "MODO_MUTE");
    if(mute_state>0){
        write_register(MODO_MUTE,1);
        ESP_LOGI("MAIN", "MODO MUTE HABILITADO");
    }else{
        write_register(MODO_MUTE,0);
        ESP_LOGI("MAIN", "MODO MUTE DESHABILITADO");
    }

    int reset_state = buscarConfiguracion("CONFIG.TXT", "MODO_RESET");
    if(reset_state>0){
        write_register(MODO_RESET,1);
        ESP_LOGI("MAIN", "MODO RESET HABILITADO");
    }else{
        write_register(MODO_RESET,0);
        ESP_LOGI("MAIN", "MODO RESET DESHABILITADO");
    }




}


int myReadUart(uart_port_t uart_num, void* buf, uint32_t length, TickType_t ticks_to_wait){
    int len = uart_read_bytes(uart_num, buf, length, pdMS_TO_TICKS(ticks_to_wait));
    if (len < 0) {
        ESP_LOGE("UART", "Error al leer de la UART %d", uart_num);
      //  return -1;
   }else if (len >0) {

        uart_write_bytes(UART_BRIDGE, (const char *) buf, len);
        uart_write_bytes(UART_DEBUG, (const char *) buf, len);
        // No se recibieron datos en el tiempo de espera

   }


    return len;

}

void enviarTrama(const char *line)
{
    PaqueteMensaje_t txPacket;

    if (line == NULL) {
        return;
    }

    const bool debug = (read_register(FLAG_DEBUG_0) != 0);

    // Copio como mucho SIZE_PAYLOAD - 1 bytes para dejar espacio al /0
    size_t copy_len = strnlen(line, SIZE_PAYLOAD - 1);

    memset(&txPacket, 0, sizeof(txPacket));      
    memcpy(txPacket.datos, line, copy_len);
    txPacket.datos[copy_len] = '\0';            
    txPacket.tipo = MSG_TYPE_TAG_NUEVO;

    if (debug) {
        ESP_LOGI("UART_ANTENA", "Trama detectada (%u bytes): %s",
                 (unsigned)copy_len, (const char *)txPacket.datos);
    }

    if(read_register(MODO_INDUCTIVO_ENABLED)==1){
        //Si la entrada no esta activa me voy sin hacer nada, no envio el TAG a la cola
        if (!read_register(DI_1_STATE)) {
            if (debug) {
                ESP_LOGE("UART_ANTENA", "TAG recibido valido pero no hay entrada del sensor inductivo : %s",
                        (const char *)txPacket.datos);
            }
            return;
        }
    }



    // no bloquea, si la cola está llena se descarta
    if (xQueueSend(xQueueMsg, &txPacket, 0) != pdPASS) {
        if (debug) {
            ESP_LOGE("UART_ANTENA", "Cola llena, descartando TAG: %s",
                     (const char *)txPacket.datos);
        }
    } else if (debug) {
        ESP_LOGI("UART_ANTENA", "Enviado a cola: %s",
                 (const char *)txPacket.datos);
    }
}


void transmitUartBridgeTASK(void* pvParameters){

    //Buffer para el bridge ANTENA(422)-BRIDGE(232)
    uint8_t rx_buffer_2[MAX_UART_BUFFER_SIZE];

    bool debug_state=true;

//    initUartAntena();
//    initUartBridge();


    for(;;){
        int len2 = uart_read_bytes(UART_BRIDGE,rx_buffer_2,sizeof(rx_buffer_2),pdMS_TO_TICKS(50));
        if(len2>0){
            uart_write_bytes(UART_ANTENA,(const char *)rx_buffer_2,len2);
            if(debug_state==true){
                if(uart_write_bytes(UART_DEBUG,(const char *)rx_buffer_2,len2)<0)
                    debug_state=false;

            }
        }


        

    }

}




uint8_t buscarFinDeLinea(const uint8_t *data, uint8_t size, const char *fin)
{
    if (data == NULL || fin == NULL)
        return 0;

    size_t fin_len = strlen(fin);
    if (fin_len == 0 || size < fin_len)
        return 0;

    uint8_t pos = 0;
    for (int i = 0; i <= (int)(size - fin_len); i++) {
        if (memcmp(&data[i], fin, fin_len) == 0) {
            pos = i;
            break;
        }
    }

    if (pos >= 0)
        ESP_LOGI("DEBUG", "Fin de linea encontrado en %"PRIu16, pos);
    else
        ESP_LOGI("DEBUG", "Fin de linea no encontrado");

    return pos;
}


void actualizarSensorInductivo(){

    unsigned char cambio=0,val=0;
    if(read_register(MODO_INDUCTIVO_ENABLED)==0){
        write_register(DO_3_STATE,1);
        //El segundo rele se fuerza de otra forma ahora
        //write_register(DO_4_STATE,0);

    }else{

        for(int i=0;i<1;i++)
        {
            val=read_register(DI_1_STATE+i);
            if(val==1)
            {//encender el rele i
                cambio=1;
            }
            write_register(DO_3_STATE+i,val);
            
        }
        if(cambio==1)
        {//delay  5 segundos
            vTaskDelay(pdMS_TO_TICKS(5000));
        }
        //write_register(DO_3_STATE,0);
        //write_register(DO_4_STATE,0);
        //Apagar todos los Reles
    }


}

void leerSensorInductivoTask(void* pvParameters){


    for(;;){
        actualizarSensorInductivo();
        vTaskDelay(pdMS_TO_TICKS(50));
    }

}


void ledAntenaConfiguradaTask(void* pvParameters){

    for(;;){
        
        if(read_register(ANTENA_INITIALIZED)!=0xFF)
            write_register(DO_4_STATE,1);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}






/* ============================================================================
 * Deteccion del protocolo de la antena (Encompass 4)
 * Referencias: E4 Reader System Guide, cap. 6 (ECP), 7-5 (#00/#01)
 *
 *  1) Pasivo: espera T_DETECCION_PASIVA_MS la primera linea que mande la antena
 *     (sign-on o tag). Si trae secuencia y CRC validos -> ECP (y se ACKea si es par).
 *     Si es una linea de texto sin CRC valido -> BASICO.
 *  2) Activo (si no llego nada): "#01\r" en basico; si contesta Done -> BASICO.
 *     Si no, "#1 01 <CRC>\r" en ECP; si contesta "#1Done..<CRC>" -> ECP.
 *     Basico va PRIMERO: un lector en basico interpretaria "#1011643" como 101N
 *     (2 bits de stop). Un lector en ECP descarta "#01\r" sin responder (6-13).
 *     Despues se manda #00 para dejar la antena en modo datos.
 * ==========================================================================*/



#define T_DETECCION_PASIVA_MS   3000    // espera del primer mensaje espontaneo
#define T_RESPUESTA_CMD_MS      1000    // espera de Done/Error a un comando
#define REINTENTOS_DETECCION    3       // rondas de deteccion activa

static char seq_host = '1';             // secuencia impar del host para ECP: 1,3,5..F

/* ---------------------------------------------------------------------------
 * Capa de linea: devuelve la proxima linea SIN '#' y SIN CR/LF, o -1 por timeout.
 * Un '#' en medio de la linea reinicia la captura (manual 6-6): descarta basura de
 * arranque y el eco en basico ("6140\r#Done" -> "Done").
 * -------------------------------------------------------------------------*/
static int leerLineaAntena(char *out, int max, int timeout_ms)
{
    int n = 0;
    bool en_msg = false;
    int64_t t_fin = esp_timer_get_time() + (int64_t)timeout_ms * 1000;

    while (esp_timer_get_time() < t_fin) {
        uint8_t c;
        if (myReadUart(UART_ANTENA, &c, 1, 10) != 1) continue;
        if (c == START_CHARACTER) { en_msg = true; n = 0; continue; }
        if (!en_msg) continue;
        if (c == '\n') {
            if (n > 0 && out[n - 1] == '\r') n--;
            if (n == 0) continue;
            out[n] = 0;
            write_register(WATCH_UART, 1);
            return n;
        }
        if (n < max - 1) out[n++] = (char)c;
        else n = 0;                                    // linea demasiado larga: descarto
    }
    return -1;
}

static bool esHexMayus(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
}

/* true si la linea tiene formato ECP: <seq hex><datos><CRC 4 hex> con CRC correcto */
static bool esTramaECP(char *l, int len)
{
    if (len < 6 || !esHexMayus(l[0])) return false;
    uint16_t crc_rx = extractMiCrc((uint8_t *)l + len - 4, 4);
    char aux = l[len - 4];
    l[len - 4] = 0;
    uint16_t crc_calc = calccrc((uint8_t *)l);
    l[len - 4] = aux;
    return crc_calc == crc_rx;
}

/* Arma y envia un comando en el protocolo indicado */
static void enviarComandoAntena(modo_antena_t modo, const char *cmd)
{
    char tx[40];
    if (modo == MODO_ANTENA_ECP) {
        char cuerpo[28];
        snprintf(cuerpo, sizeof(cuerpo), "%c%s", seq_host, cmd);
        snprintf(tx, sizeof(tx), "#%s%04X\r", cuerpo, calccrc((uint8_t *)cuerpo)); // CRC sin '#'
    } else {
        snprintf(tx, sizeof(tx), "#%s\r", cmd);
    }
    myWriteUart(UART_ANTENA, tx, strlen(tx));
}

/* Espera Done/Error. En ECP solo acepta respuestas con NUESTRA secuencia y CRC OK.
 * Los asincronos ECP (seq par) que lleguen mientras tanto se ACKean. */
static resp_antena_t esperarRespuestaAntena(modo_antena_t modo, int timeout_ms)
{
    char l[MAX_UART_BUFFER_SIZE];
    int64_t t_fin = esp_timer_get_time() + (int64_t)timeout_ms * 1000;

    for (;;) {
        int restante = (int)((t_fin - esp_timer_get_time()) / 1000);
        if (restante <= 0) return RESP_TIMEOUT;
        int len = leerLineaAntena(l, sizeof(l), restante);
        if (len < 0) return RESP_TIMEOUT;

        if (modo == MODO_ANTENA_ECP) {
            if (esTramaECP(l, len) && (hexchar_to_val(l[0]) & 0x01) == 0) {
                sendConfirmation(l[0], ACK_SEQUENCE);           // asincrono: ACK y sigo esperando
                continue;
            }
            if (l[0] != seq_host) continue;                     // no es respuesta a mi comando
            if (strstr(l, "Error")) return RESP_ERROR;          // "#nError" viene sin CRC (6-11)
            if (esTramaECP(l, len) && strstr(l, "Done")) {
                seq_host = val_to_hexchar((hexchar_to_val(seq_host) + 2) & 0x0F);   // 1,3,..F,1
                return RESP_DONE;
            }
        } else {
            if (strstr(l, "Done"))  return RESP_DONE;
            if (strstr(l, "Error")) return RESP_ERROR;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Deteccion del modo. Siempre retorna: BASICO, ECP o FALLO.
 * Deja la antena en modo datos.
 * -------------------------------------------------------------------------*/
modo_antena_t detectarModo(void)
{
    char l[MAX_UART_BUFFER_SIZE];

    /* 1) Pasivo: primer mensaje espontaneo (sign-on o tag) */
    int len = leerLineaAntena(l, sizeof(l), T_DETECCION_PASIVA_MS);
    if (len > 0) {
        ESP_LOGI("Deteccion", "Primer mensaje: [%s]", l);
        if (esTramaECP(l, len)) {
            if ((hexchar_to_val(l[0]) & 0x01) == 0)
                sendConfirmation(l[0], ACK_SEQUENCE);   // sin ACK el lector lo reenvia cada 12.7 s
            ESP_LOGI("Deteccion", "Modo ECP (pasivo)");
            return MODO_ANTENA_ECP;
        }
        ESP_LOGI("Deteccion", "Modo basico (pasivo)");
        return MODO_ANTENA_BASICO;
    }

    /* 2) Activo: la antena no mando nada */
    for (int i = 0; i < REINTENTOS_DETECCION; i++) {
        //Sospecho que estoy en modo basico
        enviarComandoAntena(MODO_ANTENA_BASICO, "01");
        if (esperarRespuestaAntena(MODO_ANTENA_BASICO, T_RESPUESTA_CMD_MS) == RESP_DONE) {
            enviarComandoAntena(MODO_ANTENA_BASICO, "00");          // vuelvo a modo datos
            if (esperarRespuestaAntena(MODO_ANTENA_BASICO, T_RESPUESTA_CMD_MS) != RESP_DONE)
                ESP_LOGE("Deteccion", "Sin Done al #00 (basico)");
            ESP_LOGI("Deteccion", "Modo basico (activo)");
            return MODO_ANTENA_BASICO;
        }

        enviarComandoAntena(MODO_ANTENA_ECP, "01");
        if (esperarRespuestaAntena(MODO_ANTENA_ECP, T_RESPUESTA_CMD_MS) == RESP_DONE) {
            enviarComandoAntena(MODO_ANTENA_ECP, "00");
            if (esperarRespuestaAntena(MODO_ANTENA_ECP, T_RESPUESTA_CMD_MS) != RESP_DONE)
                ESP_LOGE("Deteccion", "Sin Done al #00 (ECP)");
            ESP_LOGI("Deteccion", "Modo ECP (activo)");
            return MODO_ANTENA_ECP;
        }
        ESP_LOGI("Deteccion", "Sin respuesta, reintento %d", i + 1);
    }

    ESP_LOGE("Deteccion", "La antena no responde");
    return MODO_ANTENA_FALLO;
}

/* ============================================================================
 * Lectura de tags (reemplaza a leerTramas). Va DESPUES de detectarModo.c en el
 * mismo archivo: usa leerLineaAntena, esTramaECP y modo_antena_t.
 *
 * Bloqueante: se queda leyendo y RETORNA para volver a detectar cuando:
 *   - llega un sign-on ("Model E4..."): la antena se reinicio
 *   - pasan T_SIN_DATOS_MS sin ninguna linea (reemplaza al watch_dog_serialTask)
 *   - en ECP llegan MAX_CRC_MALOS tramas seguidas sin CRC valido (cambiaron el modo a mano)
 * Si en basico llega una trama ECP valida, cambia *modo a ECP sin salir.
 * ==========================================================================*/
#define T_SIN_DATOS_MS   (15 * 60 * 1000)   // 15 min sin datos -> re-detecto
#define MAX_CRC_MALOS    6

typedef enum : uint8_t {
    FIN_SIGN_ON    = 1,
    FIN_SIN_DATOS  = 2,
    FIN_CAMBIO_MODO = 3
} fin_lectura_t;

fin_lectura_t leerTags(modo_antena_t *modo)
{
    char linea[MAX_UART_BUFFER_SIZE];
    char trama[MAX_UART_BUFFER_SIZE + 1];
    uint8_t crc_malos = 0;

    for (;;) {
        int len = leerLineaAntena(linea, sizeof(linea), T_SIN_DATOS_MS);
        if (len < 0) {
            ESP_LOGE("leerTags", "Sin datos de la antena");
            return FIN_SIN_DATOS;
        }

        bool ecp_ok = esTramaECP(linea, len);
        bool impar  = esHexMayus(linea[0]) && (hexchar_to_val(linea[0]) & 0x01);

        /* Basico pero llega ECP valido: alguien activo ECP a mano */
        if (*modo == MODO_ANTENA_BASICO && ecp_ok && !impar) {
            ESP_LOGI("leerTags", "Trama ECP en modo basico: paso a ECP");
            *modo = MODO_ANTENA_ECP;
            write_register(MODO_CRC_ENABLED, 1);
        }

        if (*modo == MODO_ANTENA_ECP) {
            if (impar) continue;                         // respuesta a un comando: no es tag, sin ACK
            if (!ecp_ok) {
                if (++crc_malos >= MAX_CRC_MALOS) {
                    ESP_LOGE("leerTags", "%d tramas sin CRC valido: re-detecto", crc_malos);
                    return FIN_CAMBIO_MODO;
                }
                if (esHexMayus(linea[0]))
                    sendConfirmation(linea[0], NACK_SEQUENCE);   // pido retransmision
                continue;
            }
            crc_malos = 0;
            sendConfirmation(linea[0], ACK_SEQUENCE);
            linea[len - 4] = 0;                          // saco el CRC
        }

        if (strstr(linea, "Model E4") != NULL) {         // sign-on: la antena se reinicio
            ESP_LOGI("leerTags", "Sign-on recibido: re-detecto");
            return FIN_SIGN_ON;
        }

        /* procesarDatosTAG saltea el primer caracter: en ECP es la secuencia,
           en basico le antepongo el '#' para mantener el mismo formato */
        if (*modo == MODO_ANTENA_ECP) {
            strncpy(trama, linea, sizeof(trama) - 1);
        } else {
            trama[0] = START_CHARACTER;
            strncpy(trama + 1, linea, sizeof(trama) - 2);
        }
        trama[sizeof(trama) - 1] = 0;
        enviarTrama(trama);
    }
}



/* ============================================================================
 * Fase 2: configuracion / reset de fabrica. Va DESPUES de detectarModo.c y
 * ANTES de leerTags.c en main.c (usa enviarComandoAntena, esperarRespuestaAntena,
 * seq_host y modo_antena_t).
 *
 *  - MODO_RESET=1 (SD): #01 -> #66F -> #01 -> #6140 -> #00
 *      66F carga fabrica: basico, eco ON, XON/XOFF ON y MODO DATOS (tabla 8-2),
 *      por eso hace falta el segundo #01.
 *  - MODO_CRC=1 (SD) y la antena en basico: #01 -> #6140 -> #611 -> #00(ECP)
 *      La antena contesta el Done en el protocolo viejo y cambia en el acto (6-12).
 *  - En cualquier otro caso no se toca la antena.
 * Siempre retorna. *modo queda con el protocolo real de la antena.
 * ==========================================================================*/
#define T_RESPUESTA_LARGA_MS   3000   // 66F y 611: escriben parametros
#define REINTENTOS_CMD         3

typedef enum : uint8_t {
    CONFIG_OK          = 0,   // seguir a leerTags
    CONFIG_FALLO       = 1,   // volver a detectar
    CONFIG_RESET_OK    = 2,   // reset de fabrica terminado
    CONFIG_RESET_FALLO = 3
} resultado_config_t;

/* Comando normal: reintenta con la MISMA secuencia si no hay respuesta (6-14) */
static resp_antena_t comandoAntena(modo_antena_t modo, const char *cmd)
{
    for (int i = 0; i < REINTENTOS_CMD; i++) {
        enviarComandoAntena(modo, cmd);
        resp_antena_t r = esperarRespuestaAntena(modo, T_RESPUESTA_CMD_MS);
        if (r != RESP_TIMEOUT) return r;
        ESP_LOGI("Config", "Sin respuesta a #%s, reintento %d", cmd, i + 1);
    }
    return RESP_TIMEOUT;
}

/* Comando que cambia el protocolo (66F, 611, 610): un solo envio, porque si el Done
 * se pierde y lo reenvio, la antena ya esta en el otro protocolo y lo interpretaria mal.
 * La respuesta se acepta en cualquier formato ("Done", "3Done 8504"). */
static resp_antena_t comandoCambioProtocolo(modo_antena_t modo, const char *cmd)
{
    enviarComandoAntena(modo, cmd);
    resp_antena_t r = esperarRespuestaAntena(MODO_ANTENA_BASICO, T_RESPUESTA_LARGA_MS);
    if (modo == MODO_ANTENA_ECP && r == RESP_DONE)
        seq_host = val_to_hexchar((hexchar_to_val(seq_host) + 2) & 0x0F);
    return r;
}

static resultado_config_t resetearAntena(modo_antena_t *modo)
{
    ESP_LOGI("Config", "Reset de fabrica (antena en %s)", *modo == MODO_ANTENA_ECP ? "ECP" : "basico");

    if (comandoAntena(*modo, "01") != RESP_DONE)                 { ESP_LOGE("Config", "Fallo #01");    return CONFIG_RESET_FALLO; }
    if (comandoCambioProtocolo(*modo, "66F") != RESP_DONE)       { ESP_LOGE("Config", "Fallo #66F");   return CONFIG_RESET_FALLO; }
    *modo = MODO_ANTENA_BASICO;                                  // tabla 8-2
    write_register(MODO_CRC_ENABLED, 0);
    if (comandoAntena(*modo, "01") != RESP_DONE)                 { ESP_LOGE("Config", "Fallo #01 post 66F"); return CONFIG_RESET_FALLO; }
    if (comandoAntena(*modo, "6140") != RESP_DONE)               { ESP_LOGE("Config", "Fallo #6140");  return CONFIG_RESET_FALLO; }
    if (comandoAntena(*modo, "00") != RESP_DONE)                 { ESP_LOGE("Config", "Fallo #00");    return CONFIG_RESET_FALLO; }

    ESP_LOGI("Config", "Reset de fabrica OK");
    return CONFIG_RESET_OK;
}

static resultado_config_t activarECP(modo_antena_t *modo)
{
    ESP_LOGI("Config", "Activando ECP");

    if (comandoAntena(*modo, "01") != RESP_DONE)                 { ESP_LOGE("Config", "Fallo #01");   return CONFIG_FALLO; }
    if (comandoAntena(*modo, "6140") != RESP_DONE)               { ESP_LOGE("Config", "Fallo #6140"); return CONFIG_FALLO; }  // XON/XOFF off (7-31)
    if (comandoCambioProtocolo(*modo, "611") != RESP_DONE)       { ESP_LOGE("Config", "Fallo #611");  return CONFIG_FALLO; }
    *modo = MODO_ANTENA_ECP;
    write_register(MODO_CRC_ENABLED, 1);
    if (comandoAntena(*modo, "00") != RESP_DONE)                 { ESP_LOGE("Config", "Fallo #00 (ECP)"); return CONFIG_FALLO; }  // guarda en NVRAM

    ESP_LOGI("Config", "ECP activado");
    return CONFIG_OK;
}

resultado_config_t configurarAntenaModo(modo_antena_t *modo)
{
    // Espero a que se lea CONFIG.TXT
    while (read_register(MODO_RESET) == 0xFF || read_register(MODO_CRC_ENABLED_SD) == 0xFF)
        vTaskDelay(pdMS_TO_TICKS(200));

    if (read_register(MODO_RESET) == 1)
        return resetearAntena(modo);

    if (read_register(MODO_CRC_ENABLED_SD) == 1 && *modo == MODO_ANTENA_BASICO)
        return activarECP(modo);

    return CONFIG_OK;     // ya esta como se pidio (o MODO_CRC=0: no se toca)
}





/* ---- Tarea ---- */
void serialTaskTest(void *pvParameters)
{
    modo_antena_t modo;
    ESP_LOGI("SerialTask", "Start");

    for (;;) {
        write_register(ANTENA_INITIALIZED, 0x02);            // detectando/configurando
        modo = detectarModo();
        if (modo == MODO_ANTENA_FALLO) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        write_register(MODO_CRC_ENABLED, modo == MODO_ANTENA_ECP ? 1 : 0);

        // Fase 2: configuracion / reset
        if (read_register(MODO_RESET) == 1)
            write_register(MODO_RESET_ESTADO, 0x01);         // reset en curso
        resultado_config_t rc = configurarAntenaModo(&modo);
        if (rc == CONFIG_RESET_OK || rc == CONFIG_RESET_FALLO) {
            write_register(MODO_RESET_ESTADO, rc == CONFIG_RESET_OK ? 0x02 : 0x03);
            // Igual que antes: la tarea queda quieta hasta reiniciar (sacar MODO_RESET de la SD)
            for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
        }
        if (rc == CONFIG_FALLO) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;                                        // vuelvo a detectar
        }
        write_register(ANTENA_INITIALIZED, 0x01);            // leyendo tags

        fin_lectura_t fin = leerTags(&modo);
        ESP_LOGI("SerialTask", "Fin de lectura (%d), vuelvo a detectar", fin);
    }
}
