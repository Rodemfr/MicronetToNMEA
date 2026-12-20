#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

extern "C"
{
#include "esp_gap_bt_api.h"
#include "esp_spp_api.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
}

#define SPP_TRANSMIT_BUFFER_SIZE 4096
#define SPP_RECEIVE_BUFFER_SIZE  2048

class BtMultiSPP
{
  public:
    BtMultiSPP(uint32_t maxConnections);
    ~BtMultiSPP();

    void start(std::string deviceName);
    void stop();

    size_t printf(const char *format, ...);

    void write(uint32_t clientIndex, const uint8_t *data, size_t length);
    void transmit();

    int read();
    int available();

    uint32_t getMaxConnections() const;
    uint32_t getConnectionCount() const;

  private:
    static void        sppCallback(esp_spp_cb_event_t event, esp_spp_cb_param_t *param);
    void               handleSppEvent(esp_spp_cb_event_t event, esp_spp_cb_param_t *param);
    static void        gapCallback(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param);
    static BtMultiSPP *s_instance;
    std::mutex         bufferMutex;

    uint32_t              maxConnections_;
    bool                  started_;
    std::string           deviceName_;
    std::vector<uint32_t> connectedClients_;
    SemaphoreHandle_t     receiveBufferMutex_;
    SemaphoreHandle_t     receiveDataSemaphore_;
    uint8_t               receiveBuffer_[SPP_RECEIVE_BUFFER_SIZE];
    size_t                receiveBufferReadIndex_;
    size_t                receiveBufferWriteIndex_;
    size_t                receiveBufferCount_;
    uint8_t               transmitBuffer[SPP_TRANSMIT_BUFFER_SIZE];
    uint8_t               temporaryBuffer[SPP_TRANSMIT_BUFFER_SIZE];
    size_t                transmitBufferLength_;
    static const char    *logTag_;
};
