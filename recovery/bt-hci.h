#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BT_HCI_PDU_MAX			700
#define BT_HCI_PIN_LENGTH		4
#define BT_HCI_PIN_MAX			16
#define BT_HCI_ADDRESS_SIZE		6

extern char bt_hci_pin[BT_HCI_PIN_LENGTH + 1];
extern uint8_t bt_hci_address[BT_HCI_ADDRESS_SIZE];
extern bool bt_hci_pin_requested;

bool bt_hci_start(const char *name);
void bt_hci_stop(void);
void bt_hci_poll(void);
void bt_hci_reply_pin(const char *pin);
uint32_t bt_hci_get_free_slots(void);
bool bt_hci_queue_pdu(const uint8_t *pdu, uint32_t length);
