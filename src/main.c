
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
#define MENSAJE_DONE_CRC "1Done 686C"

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
    esperando_Done3=0x06    //Aca espero la confirmacion de que entre en modo reader
    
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


esp_timer_handle_t timed_oneshot_timer;
esp_timer_create_args_t timed_oneshot_timer_args = {
    .callback = &timer_callback,
    .arg = NULL,
    .name = "oneshot_timer"
};





void app_main() {

    //Cambia el nivel de detalle de los mensajes impresos por la consola
    esp_log_level_set("*", ESP_LOG_NONE);

    //Si el usario envia la secuencia de debug enciendo los logs de errores
    if(debugSequence()==true){

        debugConsoleEnabled=true;
        write_register(FLAG_DEBUG_0,1);
        
        //esp_log_level_set("*", CONFIG_LOG_MAXIMUM_LEVEL_DEBUG);

        esp_log_level_set("*", ESP_LOG_VERBOSE);

    }

    ESP_LOGI("FIRMWARE", "Firmware version: %s", FIRMWARE_VERSION);
    //Primero necestio los pine sdigital habilitados porque los uso para ver si inicilizo la sd card o no

    //Escribo el registro en un modo indeterminado para que se sobreescriba luegos
    write_register(MODO_CRC_ENABLED,0xFF);
    write_register(ANTENA_INITIALIZED,0XFF);
    write_register(MODO_MUTE,0XFF);
    write_register(WATCH_UART,0);//Incializo el flag del Watdog


    xTaskCreate(digitalInputsTask,"digitalTask",2*1024,NULL,1,NULL);


    //Aca ya inicilizo la sd y la configuracion de config.txt
    xTaskCreate(TAGFileTask,"TAGFileTask",2*8192,NULL,1,NULL);


    xTaskCreate(digitalOutputsTask,"DOTask",1024,NULL,1,NULL);
    //menu antes de que se terminene de inicializar el resto de las tareas
    xTaskCreate(ledsDriverTask,"userTask",2*2048,NULL,3,NULL);

    xTaskCreate(transmitUartBridgeTASK,"BRIDGETASK",2048,NULL,1,NULL);
    //Espero 1 segundo hasta que se halla leido la SD, si no se llego a leer el modo MUTE no va a funcionar
    vTaskDelay(pdMS_TO_TICKS(1000));
    
    //Si estoy en modo MUTE solo necesito inicilizar la SD, las UARTS y la tarea TAG_
    if(read_register(MODO_MUTE)==1){
        static uint8_t rx_buffer[MAX_UART_BUFFER_SIZE];
        while(1){
            //Me quedo retransmitiendo lo de la antena,
            myReadUart(UART_ANTENA,rx_buffer,1,10);
        }
            
    }

    xTaskCreate(leerSensorInductivoTask,"leerSensorInductivo",1024,NULL,1,NULL);
    // 1. Crear la cola con espacio para 10 paquetes
    xQueueMsg = xQueueCreate(10, sizeof(PaqueteMensaje_t));



    if (xQueueMsg != NULL) {
        // 2. Crear las dos tareas
        //La tarea que lee la UART antena tiene mas prioridad que la que consume los TAGs recividos
        xTaskCreate(serialTask,   "Task_Send", 2048*4, NULL, 2, NULL);
        xTaskCreate(TAGTask, "Task_Recv", 2048*4, NULL, 1, NULL);
    } else {
        write_register(SERIAL_TASK_STATE,1);
        write_register(TAGS_TASK_STATE,1);
        ESP_LOGE("MAIN", "Error al crear la cola de mensajes entre SerialTask y TAGTask.");
    }

    xTaskCreate(ledAntenaConfiguradaTask,"ledAntenaConfiguradaTask",1024,NULL,2,NULL);
    if(debugConsoleEnabled==true)
        xTaskCreate(userTask,"userTask",2*2048,NULL,3,NULL);

    //Creo la tarea, para supervisar la UART
     xTaskCreate(watch_dog_serialTask,"watch",512,NULL,3,NULL);



    



    while(1){

        //write_register(LEDRUN_STATE,read_register(LEDRUN_STATE)^0x01);
        vTaskDelay(pdMS_TO_TICKS(300));
    }
}
void watch_dog_serialTask(void* pvParameters){
    unsigned char st;

    
    while(1){
        vTaskDelay(pdMS_TO_TICKS(120000));//Que sean 2 minutos para que no se reinicie el sistema por un error de la UART
        if(read_register(WATCH_UART)==0){
            ESP_LOGE("WATCHDOG","No se recibieron datos de la UART antena en 1 segundo, reiniciando el sistema");
            //Poner rapido el led de la UART
            //Hacer flush de la uart
            st = read_register(ANTENA_INITIALIZED);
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
            len = myReadUart(UART_ANTENA,rx_buffer,MAX_UART_BUFFER_SIZE,220);
            if(len>0){
                write_register(WATCH_UART,1);//Flag de WatchDog UART
                //Luego si el Led de Run no esta en uno, lo pongo en 1 para que se vea que esta recibiendo datos de la UART antena
                if(read_register(ANTENA_INITIALIZED)==0)    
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

    esp_err_t err= uart_driver_install(UART_ANTENA, UART_ANTENA_BUFFER, 256, 0, NULL, 0);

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
                                MAX_UART_BUFFER_SIZE - pre_len, 100);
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
                                myWriteUart(UART_ANTENA, MENSAJE_2, strlen(MENSAJE_2));
                                ESP_LOGI("Configurando", "Esperando done2"); 
                                configuracion=esperando_Done2;
                                contador_reenvio=0;
                            }

                        }break;
                        case esperando_Done2:{
                            if (strncmp((const char*)rx_buffer, MENSAJE_DONE, sizeof(MENSAJE_DONE) - 1) == 0) {
                                myWriteUart(UART_ANTENA, MENSAJE_SALIR_MODO_CONFIG, strlen(MENSAJE_SALIR_MODO_CONFIG));
                                ESP_LOGI("Configurando", "Esperando doneDRC"); 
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

    //Me fijo si tengo que reintetnar el envio de algun mensaje
    /*
typedef enum : uint8_t {
    esperando_Model = 0x01,
    esperando_Copy    = 0x02,
    esperando_Done1 =0x03,
    esperando_Done2 =0x04,
    esperando_DoneCRC=0x05,
    esperando_Done3=0x06    //Aca espero la confirmacion de que entre en modo reader
    
} state_antena;
*/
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
        write_register(MODO_CRC_ENABLED,1);
        ESP_LOGI("MAIN", "MODO CRC HABILITADO");
    }else{
        write_register(MODO_CRC_ENABLED,0);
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

    initUartAntena();
    initUartBridge();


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