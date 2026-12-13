/***************************************************************************
 *                                                                         *
 * Project:  MicronetToNMEA                                                *
 * Purpose:  Driver for CC1101                                             *
 * Author:   Ronan Demoment heavily based on ELECHOUSE's driver            *
 *                                                                         *
 ***************************************************************************
 *   Copyright (C) 2021 by Ronan Demoment                                  *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.             *
 ***************************************************************************
 */

/***************************************************************************/
/*                              Includes                                   */
/***************************************************************************/

#include "RfDriver.h"
#include "BoardConfig.h"
#include "Globals.h"
#include "Micronet.h"

extern "C"
{
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
}

#include <cstring>

/***************************************************************************/
/*                              Constants                                  */
/***************************************************************************/

#define CC1101_FIFO_MAX_SIZE 60

/***************************************************************************/
/*                             Local types                                 */
/***************************************************************************/

/***************************************************************************/
/*                           Local prototypes                              */
/***************************************************************************/

/***************************************************************************/
/*                               Globals                                   */
/***************************************************************************/

const uint8_t RfDriver::preambleAndSync[MICRONET_RF_PREAMBLE_LENGTH] = {
    MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE,
    MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE,
    MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_PREAMBLE_BYTE, MICRONET_RF_SYNC_BYTE};

/***************************************************************************/
/*                              Functions                                  */
/***************************************************************************/

RfDriver::RfDriver()
    : messageFifo(nullptr), rfState(RF_STATE_RX_WAIT_SYNC), nextTransmitIndex(-1), messageBytesSent(0), frequencyOffset_MHz(0), freqTrackingNID(0),
      txTimer(nullptr), timerMux(portMUX_INITIALIZER_UNLOCKED)
{
    // memset(transmitList, 0, sizeof(transmitList));
}

RfDriver::~RfDriver()
{
    if (txTimer != nullptr)
    {
        gptimer_disable(txTimer);
        gptimer_del_timer(txTimer);
    }
}

bool RfDriver::Init(MicronetMessageFifo *messageFifo, float frequencyOffset_mHz)
{
    if (!cc1101Driver.IsConnected())
    {
        return false;
    }

    this->frequencyOffset_MHz    = frequencyOffset_mHz;
    this->messageFifo            = messageFifo;
    gptimer_config_t timerConfig = {};
    timerConfig.clk_src          = GPTIMER_CLK_SRC_APB;
    timerConfig.direction        = GPTIMER_COUNT_UP;
    timerConfig.resolution_hz    = 1000000;
    ESP_ERROR_CHECK(gptimer_new_timer(&timerConfig, &txTimer));

    gptimer_event_callbacks_t callbacks = {};
    callbacks.on_alarm                  = TimerIsr;
    ESP_ERROR_CHECK(gptimer_register_event_callbacks(txTimer, &callbacks, this));
    ESP_ERROR_CHECK(gptimer_enable(txTimer));

    cc1101Driver.Init();
    cc1101Driver.SetFrequency(
        MICRONET_RF_CENTER_FREQUENCY_MHZ +
        frequencyOffset_mHz); // Here you can set your basic frequency. The lib calculates the frequency automatically (default = 433.92).The cc1101
                              // can: 300-348 MHZ, 387-464MHZ and 779-928MHZ. Read More info from datasheet.
    cc1101Driver.SetDeviation(MICRONET_RF_DEVIATION_KHZ); // Set the Frequency deviation in kHz. Value from 1.58 to 380.85. Default is 47.60 kHz.
    cc1101Driver.SetBitrate(MICRONET_RF_BAUDRATE_BAUD / 1000.0f);
    cc1101Driver.SetBw(250);
    cc1101Driver.SetSyncWord(0x55, 0x99); // Set sync word. Must be the same for the transmitter and receiver. (Syncword high, Syncword low)
    cc1101Driver.SetLengthConfig(0); // 0 = Fixed packet length mode. 1 = Variable packet length mode. 2 = Infinite packet length mode. 3 = Reserved
    cc1101Driver.SetPacketLength(CC1101_FIFO_MAX_SIZE); // Indicates the packet length when fixed packet length mode is enabled. If variable packet
                                                        // length mode is used, this value indicates the maximum packet length allowed.
    cc1101Driver.SetPQT(4);

    // Attach callback to GDO0 pin
    // According to CC1101 configuration this callback will be executed when CC1101 will have detected Micronet's sync word
    gpio_config_t io_conf = {};
    io_conf.pin_bit_mask  = (1ULL << GDO0_PIN);
    io_conf.mode          = GPIO_MODE_INPUT;
    io_conf.pull_up_en    = GPIO_PULLUP_DISABLE;
    io_conf.pull_down_en  = GPIO_PULLDOWN_DISABLE;
    io_conf.intr_type     = GPIO_INTR_HIGH_LEVEL;

    gpio_config(&io_conf);

    gpio_install_isr_service(0);
    gpio_isr_handler_add(GDO0_PIN, RfIsr, (void *)this);

    RestartReception();

    return true;
}

void RfDriver::SetFrequencyOffset(float offset_MHz)
{
    frequencyOffset_MHz = offset_MHz;
}

void RfDriver::SetFrequency(float frequency_MHz)
{
    cc1101Driver.SetFrequency(frequency_MHz + frequencyOffset_MHz);
}

void RfDriver::SetBandwidth(RfBandwidth_t bandwidth)
{
    switch (bandwidth)
    {
    case RF_BANDWIDTH_LOW:
        cc1101Driver.SetBw(95);
        break;
    case RF_BANDWIDTH_MEDIUM:
        cc1101Driver.SetBw(125);
        break;
    default:
        cc1101Driver.SetBw(250);
        break;
    }
}

void IRAM_ATTR RfDriver::RfIsr(void *arg)
{
    RfDriver *pThis = (RfDriver *)arg;

    if ((pThis->rfState == RF_STATE_TX_TRANSMIT) || (pThis->rfState == RF_STATE_TX_LAST_TRANSMIT))
    {
        pThis->TxCallback();
    }
    else
    {
        pThis->RxCallback();
    }
}

void RfDriver::TxCallback()
{

    if (rfState == RF_STATE_TX_TRANSMIT)
    {
        int bytesInFifo;
        int bytesToLoad = transmitList[nextTransmitIndex].len - messageBytesSent;

        bytesInFifo = cc1101Driver.GetTxFifoLevel();
        if (bytesToLoad + bytesInFifo > CC1101_FIFO_MAX_SIZE)
        {
            bytesToLoad = CC1101_FIFO_MAX_SIZE - bytesInFifo;
        }

        cc1101Driver.WriteArrayTxFifo(&transmitList[nextTransmitIndex].data[messageBytesSent], bytesToLoad);
        messageBytesSent += bytesToLoad;

        if (messageBytesSent >= transmitList[nextTransmitIndex].len)
        {
            rfState = RF_STATE_TX_LAST_TRANSMIT;
            cc1101Driver.IrqOnTxFifoUnderflow();
        }
    }
    else
    {
        transmitList[nextTransmitIndex].startTime_us = 0;
        nextTransmitIndex                            = -1;

        RestartReception();
        ScheduleTransmit();
    }
}

void RfDriver::RxCallback()
{
    // TODO : don't use static fields, use attributes of RfDriver class instead.
    static MicronetMessage_t message;
    static int               dataOffset;
    static int               packetLength;
    static uint32_t          startTime_us;
    uint8_t                  nbBytes;

    if (rfState == RF_STATE_RX_WAIT_SYNC)
    {
        // When we reach this point, we know that a packet is under reception by CC1101. We will not wait the end of this reception and will
        // start collecting bytes right now. This way we will be able to receive packets that are longer than FIFO size and we will instruct
        // CC1101 to change packet size on the fly as soon as we will have identified the length field
        rfState      = RF_STATE_RX_HEADER;
        startTime_us = static_cast<uint32_t>(esp_timer_get_time()) - PREAMBLE_LENGTH_IN_US;
        packetLength = -1;
        dataOffset   = 0;

        // How many bytes are already in the FIFO ?
        nbBytes = cc1101Driver.GetRxFifoLevel();

        // Check for FIFO overflow
        if (nbBytes > 64)
        {
            // Yes : ignore current packet and restart CC1101 reception for the next packet
            RestartReception();
            return;
        }

        startTime_us -= nbBytes * BYTE_LENGTH_IN_US;
    }
    else if ((rfState == RF_STATE_RX_HEADER) || (rfState == RF_STATE_RX_PAYLOAD))
    {
        nbBytes = cc1101Driver.GetRxFifoLevel();
        // Check for FIFO overflow
        if (nbBytes > 64)
        {
            // Yes : ignore current packet and restart CC1101 reception for the next packet
            RestartReception();
            return;
        }
    }
    else
    {
        // GDO0 RX ISR is not supposed to be triggered in this state
        return;
    }

    // Are there new bytes in the FIFO ?
    if ((nbBytes > 0) && ((dataOffset < packetLength) || (packetLength < 0)))
    {
        // Yes : read them
        if (dataOffset + nbBytes > MICRONET_MAX_MESSAGE_LENGTH)
        {
            // Received data size exceeds max message size, something must have gone wrong : restart listening
            RestartReception();
            return;
        }
        cc1101Driver.ReadRxFifo(message.data + dataOffset, nbBytes);
        dataOffset += nbBytes;

        // Check if we have reached the packet length field
        if ((rfState == RF_STATE_RX_HEADER) && (dataOffset >= (MICRONET_LEN_OFFSET_1 + 2)))
        {
            rfState = RF_STATE_RX_PAYLOAD;
            // Yes : check that this is a valid length
            if ((message.data[MICRONET_LEN_OFFSET_1] == message.data[MICRONET_LEN_OFFSET_2]) &&
                (message.data[MICRONET_LEN_OFFSET_1] < MICRONET_MAX_MESSAGE_LENGTH - 3) &&
                ((message.data[MICRONET_LEN_OFFSET_1] + 2) >= MICRONET_PAYLOAD_OFFSET))
            {
                packetLength = message.data[MICRONET_LEN_OFFSET_1] + 2;
                // Update CC1101's packet length register
                cc1101Driver.SetPacketLength(packetLength);
            }
            else
            {
                // The packet length is not valid : ignore current packet and restart CC1101 reception for the next packet
                RestartReception();
                return;
            }
        }
    }

    if ((dataOffset < packetLength) || (packetLength < 0))
    {
        return;
    }

    // Restart CC1101 reception as soon as possible not to miss the next packet
    RestartReception();
    // Fill message structure
    message.len          = packetLength;
    message.rssi         = cc1101Driver.GetRssi();
    message.startTime_us = startTime_us;
    message.endTime_us   = startTime_us + PREAMBLE_LENGTH_IN_US + packetLength * BYTE_LENGTH_IN_US + GUARD_TIME_IN_US;
    message.action       = MICRONET_ACTION_RF_NO_ACTION;
    messageFifo->PushIsr(message);

    // Only perform frequency tracking if the feature has been explicitly enabled
    if (freqTrackingNID != 0)
    {
        unsigned int networkId = message.data[MICRONET_NUID_OFFSET];
        networkId              = (networkId << 8) | message.data[MICRONET_NUID_OFFSET + 1];
        networkId              = (networkId << 8) | message.data[MICRONET_NUID_OFFSET + 2];
        networkId              = (networkId << 8) | message.data[MICRONET_NUID_OFFSET + 3];

        // Only track if message is from the master of our network
        if ((message.data[MICRONET_MI_OFFSET] == MICRONET_MESSAGE_ID_MASTER_REQUEST) && (networkId == freqTrackingNID))
        {
            cc1101Driver.UpdateFreqOffset();
        }
    }
}

void RfDriver::RestartReception()
{
    cc1101Driver.SetSidle();
    cc1101Driver.FlushRxFifo();
    cc1101Driver.SetFifoThreshold(CC1101_RXFIFOTHR_16);
    cc1101Driver.IrqOnRxFifoThreshold();
    cc1101Driver.SetSyncMode(2);
    cc1101Driver.SetLengthConfig(0);
    cc1101Driver.SetPacketLength(CC1101_FIFO_MAX_SIZE);
    rfState = RF_STATE_RX_WAIT_SYNC;
    cc1101Driver.SetRx();
}

void RfDriver::Transmit(MicronetMessageFifo *txMessageFifo)
{
    int nbMessages = txMessageFifo->GetNbMessages();

    MicronetMessage_t *txMessage;
    while ((txMessage = txMessageFifo->Peek()) != nullptr)
    {
        Transmit(txMessage);
        txMessageFifo->DeleteMessage();
    }

    if (nbMessages > 0)
    {
        printf("TX : %d msgs\r\n", nbMessages);
    }
}

void RfDriver::Transmit(MicronetMessage_t *message)
{
    bool       isrContext = xPortInIsrContext();
    BaseType_t savedInterruptLevel;

    if (isrContext)
    {
        savedInterruptLevel = taskENTER_CRITICAL_FROM_ISR();
    }
    else
    {
        taskENTER_CRITICAL(&timerMux);
    }

    int transmitIndex = GetFreeTransmitSlot();

    if (transmitIndex >= 0)
    {
        transmitList[transmitIndex].action       = message->action;
        transmitList[transmitIndex].startTime_us = message->startTime_us;
        transmitList[transmitIndex].len          = message->len;
        if ((message->len > 0) && (message->len <= MICRONET_MAX_MESSAGE_LENGTH))
        {
            memcpy(transmitList[transmitIndex].data, message->data, message->len);
        }
        else
        {
            message->len = 0;
        }
    }

    ScheduleTransmit();

    if (isrContext)
    {
        taskEXIT_CRITICAL_FROM_ISR(savedInterruptLevel);
    }
    else
    {
        taskEXIT_CRITICAL(&timerMux);
    }
}

void RfDriver::ScheduleTransmit()
{
    int32_t  transmitIndex = -1;
    uint32_t transmitDelay = 0;

    do
    {
        transmitIndex = GetNextTransmitIndex();
        if (transmitIndex < 0)
        {
            // No new transmit to schedule : leave
            return;
        }
        // Check that we are not already late for this transmit
        uint32_t now  = static_cast<uint32_t>(esp_timer_get_time());
        transmitDelay = transmitList[transmitIndex].startTime_us - now - txProgDelay_us;
        if (transmitDelay > 60000000UL)
        {
            // transmitDelay is more than 1 minute away, this is invalid
            transmitList[transmitIndex].action = MICRONET_ACTION_RF_NO_ACTION;
            transmitIndex                      = -1;
        }
    } while (transmitIndex < 0);

    // A new transmit is to be scheduled : stop current timer
    gptimer_stop(txTimer);
    gptimer_set_raw_count(txTimer, 0);
    nextTransmitIndex                  = transmitIndex;
    gptimer_alarm_config_t alarmConfig = {};
    alarmConfig.alarm_count            = transmitDelay;
    ESP_ERROR_CHECK(gptimer_set_alarm_action(txTimer, &alarmConfig));
    ESP_ERROR_CHECK(gptimer_start(txTimer));

    return;
}

int RfDriver::GetNextTransmitIndex()
{
    uint32_t minTime         = 0xffffffff;
    int      minIndex        = -1;
    bool     upperTimestamps = false;
    bool     lowerTimestamps = false;
    bool     timeWrap        = false;

    for (int i = 0; i < TRANSMIT_LIST_SIZE; i++)
    {
        if (transmitList[i].action != MICRONET_ACTION_RF_NO_ACTION)
        {
            if (transmitList[i].startTime_us > 0xC0000000UL)
            {
                upperTimestamps = true;
            }
            else if (transmitList[i].startTime_us < 0x40000000UL)
            {
                lowerTimestamps = true;
            }
        }
    }

    timeWrap = lowerTimestamps && upperTimestamps;

    for (int i = 0; i < TRANSMIT_LIST_SIZE; i++)
    {
        if (transmitList[i].action != MICRONET_ACTION_RF_NO_ACTION)
        {
            if ((!timeWrap) || (transmitList[i].startTime_us > 0xC0000000UL))
            {
                if (transmitList[i].startTime_us <= minTime)
                {
                    minTime  = transmitList[i].startTime_us;
                    minIndex = i;
                }
            }
        }
    }

    return minIndex;
}

int RfDriver::GetFreeTransmitSlot()
{
    int freeIndex = -1;

    for (int i = 0; i < TRANSMIT_LIST_SIZE; i++)
    {
        if (transmitList[i].startTime_us == 0)
        {
            freeIndex = i;
            break;
        }
    }

    return freeIndex;
}

bool IRAM_ATTR RfDriver::TimerIsr(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *userData)
{
    (void)timer;
    (void)edata;

    RfDriver *pThis = (RfDriver *)userData;

    pThis->TransmitCallback();

    return false;
}

void RfDriver::TransmitCallback()
{
    if (nextTransmitIndex < 0)
    {
        RestartReception();
        return;
    }

    // int32_t triggerDelay_us = transmitList[nextTransmitIndex].startTime_us - static_cast<uint32_t>(esp_timer_get_time());
    // if (triggerDelay_us < txProgDelay_us + 100)
    // {
    //     ScheduleTransmit();
    //     return;
    // }

    if (transmitList[nextTransmitIndex].action == MICRONET_ACTION_RF_LOW_POWER)
    {
        transmitList[nextTransmitIndex].startTime_us = 0;
        nextTransmitIndex                            = -1;

        cc1101Driver.LowPower();
        rfState = RF_STATE_RX_WAIT_SYNC;

        ScheduleTransmit();
    }
    else if (transmitList[nextTransmitIndex].action == MICRONET_ACTION_RF_ACTIVE_POWER)
    {
        transmitList[nextTransmitIndex].startTime_us = 0;
        nextTransmitIndex                            = -1;

        cc1101Driver.ActivePower();
        RestartReception();

        ScheduleTransmit();
    }
    else if (rfState == RF_STATE_RX_WAIT_SYNC)
    {
        rfState = RF_STATE_TX_TRANSMIT;

        // Change CC1101 configuration for transmission
        cc1101Driver.SetSidle();
        cc1101Driver.IrqOnTxFifoThreshold();
        cc1101Driver.SetSyncMode(0);
        cc1101Driver.SetLengthConfig(2);
        cc1101Driver.SetFifoThreshold(CC1101_TXFIFOTHR_9);
        cc1101Driver.FlushTxFifo();

        // Fill FIFO with preamble's first byte
        cc1101Driver.WriteTxFifo(MICRONET_RF_PREAMBLE_BYTE);

        // Check if we are well aligned with the expected start time of the transmission
        // If not, we will adjust the delay needed to program CC1101 before sending the first byte in order to compensate for this misalignment
        ComputeTxProgDelay();

        // Start transmission as soon as we have the first byte available in FIFO to minimize latency
        cc1101Driver.SetTx();

        // Fill FIFO with rest of preamble and sync byte
        cc1101Driver.WriteArrayTxFifo(static_cast<const uint8_t *>(preambleAndSync), sizeof(preambleAndSync));

        messageBytesSent = 0;
    }
    else
    {
        ScheduleTransmit();
    }
}

void RfDriver::EnableFrequencyTracking(uint32_t networkId)
{
    freqTrackingNID = networkId;
}

void RfDriver::DisableFrequencyTracking()
{
    freqTrackingNID = 0;
}

/**
 * StartCWTransmit
 *
 * Start continuous wave transmission by delegating to the CC1101 driver.
 *
 * This configures the RF hardware to transmit an unmodulated carrier
 * at the currently configured frequency.
 */
void RfDriver::StartCWTransmit()
{
    cc1101Driver.StartCWTransmit();
}

/**
 * StopCWTransmit
 *
 * Stop continuous wave transmission by delegating to the CC1101 driver.
 *
 * Returns the RF hardware to idle state.
 */
void RfDriver::StopCWTransmit()
{
    cc1101Driver.StopCWTransmit();
    cc1101Driver.SetFrequency(MICRONET_RF_CENTER_FREQUENCY_MHZ + frequencyOffset_MHz);
    cc1101Driver.SetDeviation(MICRONET_RF_DEVIATION_KHZ);
    cc1101Driver.SetBitrate(MICRONET_RF_BAUDRATE_BAUD / 1000.0f);
    cc1101Driver.SetBw(250);
    cc1101Driver.SetSyncWord(0x55, 0x99);
    cc1101Driver.SetLengthConfig(0);
    cc1101Driver.SetPacketLength(CC1101_FIFO_MAX_SIZE);
    cc1101Driver.SetPQT(4);
}

void RfDriver::StartCWSweep()
{
    cc1101Driver.StartCWSweep(125.0, 25.0, 6);
}

void RfDriver::ComputeTxProgDelay()
{
    int32_t triggerDelay = static_cast<uint32_t>(esp_timer_get_time()) - transmitList[nextTransmitIndex].startTime_us;

    if ((txTimerDelayMin_us < 0) || (txTimerDelayCout >= 30))
    {
        txProgDelay_us += txTimerDelayMin_us;
        txTimerDelayCout   = 0;
        txTimerDelay_us    = 0;
        txTimerDelayMin_us = 1000;
        txTimerDelayMax_us = -1000;
        txTimerDelayAcc_us = 0;
    }

    txTimerDelay_us = triggerDelay;
    if (txTimerDelay_us < txTimerDelayMin_us)
    {
        txTimerDelayMin_us = txTimerDelay_us;
    }
    if (txTimerDelay_us > txTimerDelayMax_us)
    {
        txTimerDelayMax_us = txTimerDelay_us;
    }
    txTimerDelayAcc_us += txTimerDelay_us;
    txTimerDelayCout++;
}

void RfDriver::PrintTxTimerStats()
{
    if (txTimerDelayCout > 0)
    {
        uint32_t avgDelay = txTimerDelayAcc_us / txTimerDelayCout;
        printf("Tx timer delay stats: prog=%ld us, min=%ld us, max=%ld us, avg=%ld us, count=%ld\r\n", txProgDelay_us, txTimerDelayMin_us,
               txTimerDelayMax_us, avgDelay, txTimerDelayCout);
        int32_t  nextIndex = nextTransmitIndex;
        uint32_t now       = static_cast<uint32_t>(esp_timer_get_time());
        printf("NI: %ld", nextIndex);
        if (nextIndex >= 0)
        {
            int32_t delta_us = transmitList[nextIndex].startTime_us - now;
            printf(" (%ld)\r\n", delta_us);
        }
        else
        {
            printf(" (-1)\r\n");
        }
    }
}