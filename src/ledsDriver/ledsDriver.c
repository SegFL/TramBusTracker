    
//Este driver deberia encargarse de leer dataStruct
// y decidir que led hacer titilar y a que velocidad
#include "ledsDriver.h"

#define cantidadleds 3
#define PERIODO_BASE_LEDS 20

void updateStates();
bool updateStatesModoReset();
void setLed(int i, bool titila, bool valor, unsigned char periodo, bool sync);
//El periodo real del led sera 2*T*periodo.
//Donde T es el tiempo de interrupcion de ledsDriverUpdate
typedef struct{
    bool led_value;
    bool titilante_flag;
    unsigned char periodo;
    unsigned char contador;
    unsigned short reg;

}info_led_t;


static info_led_t leds[cantidadleds];


static int register_ [cantidadleds];

bool ledsDriverInit(){


    //El led de RUN se actualiza de form
    gpio_reset_pin(LED_RUN);
    gpio_set_direction(LED_RUN, GPIO_MODE_OUTPUT);
    gpio_set_level(LED_RUN, 1);



    //Asocio los registros de la estructura de datos a cada pin
    register_[0]=LED_SD_STATE;
    register_[1]=LED_TAG_STATE;
    gpio_reset_pin(register_[0]);
    gpio_set_direction(register_[0], GPIO_MODE_OUTPUT);
    gpio_set_level(register_[0],1);

    leds[0].led_value = false;
    leds[0].titilante_flag = false;
    leds[0].periodo = LED_SD_BASE_PERIOD;
    leds[0].contador = leds[0].periodo;
    leds[0].reg=register_[0];

    //Led de TAG
    gpio_reset_pin(register_[1]);
    gpio_set_direction(register_[1], GPIO_MODE_OUTPUT);
    gpio_set_level(register_[1],1);

    leds[1].led_value = false;
    leds[1].titilante_flag = false;
    leds[1].periodo = LED_TAG_BASE_PERIOD;
    leds[1].contador = leds[1].periodo;
    leds[1].reg=register_[1];


    register_[2]           = LED_RUN;           
    leds[2].led_value      = true;               // fijo hasta conocer el estado
    leds[2].titilante_flag = false;
    leds[2].periodo        = LED_TAG_BASE_PERIOD;
    leds[2].contador       = leds[2].periodo;
    leds[2].reg            = register_[2];

    ledsDriverUpdate();
    return true;   
    



}

unsigned char ledsDriverUpdate(){
    updateStates();
    for(int i=0;i<cantidadleds;i++){
        if(leds[i].titilante_flag){
            if(leds[i].contador==0){
                leds[i].led_value = !leds[i].led_value;
                leds[i].contador  = leds[i].periodo;
            }
            leds[i].contador--;
        }
        gpio_set_level(register_[i], !leds[i].led_value);   // activo en bajo
    }
    write_register(LEDRUN_STATE, leds[cantidadleds-1].led_value); // si alguien lo lee
    return 0;                                // bloque duplicado eliminado
}



//Se modifican los registros de los leds, se acutalizan periodos de titilante y secuencias
void updateStates(){


    if(updateStatesModoReset())
        return;

    //Led SD
    if(read_register(SD_STATE) == 0){//Todo OK-> led apagado
        leds[0].titilante_flag=false;
        leds[0].led_value=false;
    }else if(read_register(SD_FILE)!=0){//Si el problema es el archivo titila rapido
        leds[0].titilante_flag=true;
        leds[0].periodo = LED_SD_BASE_PERIOD / 4;
    }else{                              //Si falla la SD pero no es el archivo titila lento
        leds[0].titilante_flag=true;
        leds[0].periodo = LED_SD_BASE_PERIOD ;
    }
    

    //Led TAG
    //Si solo aplico cambios cuando el contador es 0 hago que siempre se vea al menos un
    //ciclo del led
            
    
    if(read_register(MODO_MUTE)==1){
            leds[1].titilante_flag=true;
            leds[1].periodo = LED_TAG_BASE_PERIOD*4;//Titila lento
    }else{  //Si no estoy en modo MUTE tiene sentido fijarse el tema de las TAGS
        if(read_register(TAGS_BUSCANDO_SD)==0){
            leds[1].titilante_flag=false;
            leds[1].led_value=false;
        }else{  
            leds[1].titilante_flag=true;
            leds[1].periodo = LED_TAG_BASE_PERIOD;
        } 
    }


    unsigned char st = read_register(ANTENA_INITIALIZED);
    if(st == 0xFF){                 // sin definir: fijo
        leds[2].titilante_flag = true;
        leds[2].periodo        = LED_TAG_BASE_ANTENA*4;
        leds[2].contador==0;
    }else if(st == 0x02){           // configurando: rápido
        leds[2].titilante_flag = true;
        leds[2].periodo        = LED_TAG_BASE_ANTENA/4;
        leds[2].contador==0;
    }else if(st == 0x01){           // lista: lento
        leds[2].titilante_flag = true;
        leds[2].periodo        = LED_TAG_BASE_ANTENA*2;
        leds[2].contador==0;
    }
   



    




}


#define LED_RESET_RAPIDO   5    // 5*10ms -> toggle 50ms, periodo 100ms
#define LED_RESET_ERROR   10    // 10*10ms -> toggle 100ms, periodo 200ms

// Pone un led en un estado fijo o titilante. 'sync' reinicia fase para alinear varios leds.
void setLed(int i, bool titila, bool valor, unsigned char periodo, bool sync){
    leds[i].titilante_flag = titila;
    leds[i].periodo        = periodo;
    if(!titila || sync){
        leds[i].led_value = valor;
        leds[i].contador  = periodo;
    }
}

// Devuelve true si el modo reset tomó el control de los leds
bool updateStatesModoReset(){
    static unsigned char estado_prev = 0xFE;

    if(read_register(MODO_RESET) != 1){
        estado_prev = 0xFE;
        return false;
    }

    unsigned char est  = read_register(MODO_RESET_ESTADO);
    bool sync = (est != estado_prev);   // al cambiar de estado alineo la fase de los 3
    estado_prev = est;

    switch(est){
        case 0x01:  // configurando
            setLed(0, false, false, LED_RESET_RAPIDO, sync);
            setLed(1, false, false, LED_RESET_RAPIDO, sync);
            setLed(2, true,  true,  LED_RESET_RAPIDO, sync);
            break;
        case 0x02:  // OK: los 3 titilando sincronizados
            setLed(0, true, true, LED_RESET_ERROR, sync);
            setLed(1, true, true, LED_RESET_ERROR, sync);
            setLed(2, true, true, LED_RESET_ERROR, sync);
            break;
        case 0x03:  // error: los 3 fijos encendidos
            setLed(0, false, true, LED_RESET_ERROR, sync);
            setLed(1, false, true, LED_RESET_ERROR, sync);
            setLed(2, false, true, LED_RESET_ERROR, sync);
            break;
        default:    // todavía no arrancó
            setLed(0, false, false, LED_RESET_ERROR, sync);
            setLed(1, false, false, LED_RESET_ERROR, sync);
            setLed(2, false, true,  LED_RESET_ERROR, sync);
            break;
    }
    return true;
}
