#include "my_adc_component.h"

#include "driver/i2s_common.h"
#include "driver/i2s_types.h"
#include "esp_check.h"
#include "esp_err.h"

#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/idf_additions.h"
#include "hal/i2s_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/projdefs.h"
#include "portmacro.h"
#include "sdkconfig.h"
#include <stddef.h>
#include <stdint.h>

#define BUF_SIZE 512

static const char* TAG = "my-adc";



static i2s_chan_handle_t rx_chan;
extern TaskHandle_t adc_task_handle;

esp_err_t my_adc_init(void) {
    if(rx_chan != NULL){
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err;

    i2s_chan_config_t rx_chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    err = i2s_new_channel(&rx_chan_cfg, NULL, &rx_chan);
    if (err != ESP_OK){
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        return err;
    }

    i2s_std_config_t rx_std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = CONFIG_I2S_MCLK_GPIO,
            .bclk = CONFIG_I2S_BCLK_GPIO,
            .ws = CONFIG_I2S_WS_GPIO,
            .din = CONFIG_I2S_DIN_GPIO,
            .dout = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = true,
            }
        }
    };
    err = i2s_channel_init_std_mode(rx_chan, &rx_std_cfg);
    if(err != ESP_OK){
        ESP_LOGE(TAG, "i2s_channel_init_std_mode failed: %s", esp_err_to_name(err));
        esp_err_t inner_err = i2s_del_channel(rx_chan);
        if(inner_err != ESP_OK){
            ESP_LOGE(TAG, "i2s_del_channel failed: %s", esp_err_to_name(inner_err));
            return err;
        }
        rx_chan = NULL;
        return err;
    }
    return ESP_OK;
}

void my_adc_read_task(void *args)
{
    bool enabled = false;
    esp_err_t err = ESP_OK;
    esp_err_t inner_err = ESP_OK;

    if(rx_chan == NULL){
        ESP_LOGE(TAG, "rx_chan is NULL");
        goto cleanup;
    }

    if(args == NULL){
        ESP_LOGE(TAG, "args is NULL");
        goto cleanup;
    }

    adc_task_handle = xTaskGetCurrentTaskHandle();
    if(adc_task_handle == NULL){
        ESP_LOGE(TAG, "adc_task_handle is NULL");
        goto cleanup;
    }
    
    RingbufHandle_t buf_handle = (RingbufHandle_t)args;
    size_t max_item_size = xRingbufferGetMaxItemSize(buf_handle);
    int32_t samples[BUF_SIZE / sizeof(int32_t)];
    if(sizeof(samples) > max_item_size) {
        ESP_LOGE(TAG, "Ringbuffer size is smaller than samples size");
        goto cleanup;
    }
    size_t r_bytes = 0;


    err = i2s_channel_enable(rx_chan);
    if(err != ESP_OK){
        ESP_LOGE(TAG, "i2s_channel_enable failed: %s", esp_err_to_name(err));
        goto cleanup;
    }
    enabled = true;

    while (1) {
        if(ulTaskNotifyTake(pdTRUE, 0) > 0){
            goto cleanup;
        }
        r_bytes = 0;
        
        err = i2s_channel_read(
                rx_chan,
                samples,
                sizeof(samples),
                &r_bytes,
                CONFIG_ADC_READ_TIMEOUT_MS
            );
        switch (err) {
            case ESP_OK:
                break;
            // タイムアウトの場合
            case ESP_ERR_TIMEOUT:
                ESP_LOGW(TAG, "i2s_channel_read timeout");
                break;
            // ぬるぽかRX handleでない場合
            case ESP_ERR_INVALID_ARG:
            // 準備ができていない場合
            case ESP_ERR_INVALID_STATE:
                ESP_LOGE(TAG, "i2s_channel_read failed: %s", esp_err_to_name(err));
                goto cleanup;
            default:
                ESP_LOGE(TAG, "Unexpected error");
                goto cleanup;
        }

        if(r_bytes == 0){
            continue;
        }

        BaseType_t res = xRingbufferSend(
            buf_handle,
            samples,
            r_bytes,
            pdMS_TO_TICKS(CONFIG_RINGBUF_SEND_TIMEOUT_MS)
        );
        if(res != pdTRUE){
            ESP_LOGW(TAG, "xRingbufferSend is timed out");
        }
        
    }

cleanup: 
    if(enabled){
        inner_err = i2s_channel_disable(rx_chan);
        if(inner_err != ESP_OK){
            ESP_LOGE(TAG, "i2s_channel_disable is failed: %s", esp_err_to_name(inner_err));
        } else {
            enabled = false;
        }
    }
    
    if(!enabled){
        if(rx_chan != NULL){
            inner_err = i2s_del_channel(rx_chan);
            if(inner_err != ESP_OK){
                ESP_LOGE(TAG, "i2s_del_channel failed: %s", esp_err_to_name(inner_err));
            } else {
                rx_chan = NULL;
            }
        }
    } else {
        ESP_LOGE(TAG, "i2s_del_channel is not called");
    }

    if(!enabled && rx_chan == NULL){
        adc_task_handle = NULL;
        ESP_LOGI(TAG, "my_adc_read_task stopped");
        vTaskDelete(NULL);
    } else {
        ESP_LOGE(TAG, "i2s cleanup failed");
        while(1){
            //異常時にタスク終了をさせない
            //上位への異常通達と異常処理は今後実装
            vTaskSuspend(NULL);
        }
    }
}