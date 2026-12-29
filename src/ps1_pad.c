#include "ps1_pad.h"
#include "ps1_bus.h"

static uint16_t pad_buttons = 0xFFFFU; /* active-low: 0 = pressionado */
static uint16_t last_pressed_mask = 0x0000U;

static uint16_t joy_mode = 0x000DU;
static uint16_t joy_ctrl = 0x0000U;
static uint16_t joy_baud = 0x0088U;

static uint8_t rx_byte = 0xFFU;
static int rx_has_data = 0;

static int pad_step = 0;
static int ack_pending = 0;
static int32_t ack_timer = 0;
static int ack_level = 0;
static int joy_irq = 0;

static uint32_t stat_tx_count = 0U;
static uint32_t stat_poll_count = 0U;

static void pad_reset_transfer(void) {
    pad_step = 0;
    ack_pending = 0;
    ack_timer = 0;
    ack_level = 0;
    rx_has_data = 0;
    rx_byte = 0xFFU;
}

void ps1_pad_init(void) {
    pad_buttons = 0xFFFFU;
    last_pressed_mask = 0x0000U;
    joy_mode = 0x000DU;
    joy_ctrl = 0x0000U;
    joy_baud = 0x0088U;
    joy_irq = 0;
    stat_tx_count = 0U;
    stat_poll_count = 0U;
    pad_reset_transfer();
}

void ps1_pad_set_buttons(uint16_t pressed_mask) {
    last_pressed_mask = pressed_mask;
    pad_buttons = (uint16_t)(~pressed_mask);
}

void ps1_pad_tick(uint32_t cycles) {
    if (!ack_pending) return;

    ack_timer -= (int32_t)cycles;
    if (ack_timer <= 0) {
        ack_pending = 0;
        ack_level = 1;
        if (joy_ctrl & 0x1000U) { /* ACK Interrupt Enable */
            joy_irq = 1;
            ps1_bus_raise_irq(7U);
        }
    }
}

static uint32_t build_joy_stat(void) {
    uint32_t st = 0x00000005U; /* TX Ready 1 + TX Ready 2 */
    if (rx_has_data) st |= 0x00000002U;
    if (ack_level)   st |= 0x00000080U;
    if (joy_irq)     st |= 0x00000200U;
    return st;
}

static void handle_tx_byte(uint8_t tx) {
    int slot = (joy_ctrl & 0x2000U) ? 1 : 0;
    int selected = (joy_ctrl & 0x0002U) != 0;
    int send_ack = 0;

    stat_tx_count++;
    ack_level = 0;

    if (!selected || slot != 0) {
        rx_byte = 0xFFU;
        rx_has_data = 1;
        ack_pending = 0;
        return;
    }

    switch (pad_step) {
        case 0:
            if (tx == 0x01U) {
                rx_byte = 0xFFU;
                pad_step = 1;
                send_ack = 1;
            } else {
                rx_byte = 0xFFU;
                pad_step = 0;
            }
            break;

        case 1:
            if (tx == 0x42U) {
                rx_byte = 0x41U; /* Digital Pad ID low */
                pad_step = 2;
                send_ack = 1;
            } else {
                rx_byte = 0xFFU;
                pad_step = 0;
            }
            break;

        case 2:
            rx_byte = 0x5AU; /* Pad ID high */
            pad_step = 3;
            send_ack = 1;
            break;

        case 3:
            rx_byte = (uint8_t)(pad_buttons & 0xFFU);
            pad_step = 4;
            send_ack = 1;
            break;

        case 4:
            rx_byte = (uint8_t)((pad_buttons >> 8) & 0xFFU);
            pad_step = 0;
            send_ack = 0; /* Ultimo byte nao gera ACK */
            stat_poll_count++;
            break;

        default:
            rx_byte = 0xFFU;
            pad_step = 0;
            break;
    }

    rx_has_data = 1;

    if (send_ack) {
        ack_pending = 1;
        ack_timer = 32; /* Dispara no proximo tick para evitar timeout */
    } else {
        ack_pending = 0;
    }
}

static uint8_t handle_rx_byte(void) {
    uint8_t val = rx_has_data ? rx_byte : 0xFFU;
    rx_has_data = 0;
    /* Nao limpar ack_level aqui: no PS1 real o ACK segue ate ser limpo por CTRL/novo TX/CS */
    return val;
}

static void handle_ctrl_write(uint16_t val) {
    if (val & 0x0040U) { /* Reset (write-only) */
        joy_mode = 0x000DU;
        joy_ctrl = 0x0000U;
        joy_baud = 0x0088U;
        joy_irq = 0;
        pad_reset_transfer();
        return;
    }

    joy_ctrl = (uint16_t)(val & 0x3F0FU); /* Nao retem bits write-only (0x0010 e 0x0040) */

    if (val & 0x0010U) { /* Acknowledge IRQ (write-only) */
        joy_irq = 0;
        ack_level = 0;
    }

    if (!(joy_ctrl & 0x0002U)) { /* CS solto */
        pad_reset_transfer();
    }
}

uint32_t ps1_pad_read32(uint32_t addr) {
    uint32_t reg = addr & 0x0FU;
    switch (reg) {
        case 0x0U: return (uint32_t)handle_rx_byte();
        case 0x4U: return build_joy_stat();
        case 0x8U: return (uint32_t)joy_mode | ((uint32_t)joy_ctrl << 16);
        case 0xCU: return ((uint32_t)joy_baud << 16);
        default:   return 0U;
    }
}

uint16_t ps1_pad_read16(uint32_t addr) {
    uint32_t reg = addr & 0x0FU;
    switch (reg) {
        case 0x0U: return (uint16_t)handle_rx_byte();
        case 0x4U: return (uint16_t)(build_joy_stat() & 0xFFFFU);
        case 0x6U: return (uint16_t)(build_joy_stat() >> 16);
        case 0x8U: return joy_mode;
        case 0xAU: return joy_ctrl;
        case 0xEU: return joy_baud;
        default:   return 0U;
    }
}

uint8_t ps1_pad_read8(uint32_t addr) {
    uint32_t reg = addr & 0x0FU;
    switch (reg) {
        case 0x0U: return handle_rx_byte();
        case 0x4U: return (uint8_t)(build_joy_stat() & 0xFFU);
        case 0x5U: return (uint8_t)((build_joy_stat() >> 8) & 0xFFU);
        case 0x6U:
        case 0x7U: return 0x00U;
        case 0x8U: return (uint8_t)(joy_mode & 0xFFU);
        case 0x9U: return (uint8_t)(joy_mode >> 8);
        case 0xAU: return (uint8_t)(joy_ctrl & 0xFFU);
        case 0xBU: return (uint8_t)(joy_ctrl >> 8);
        case 0xCU:
        case 0xDU: return 0x00U;
        case 0xEU: return (uint8_t)(joy_baud & 0xFFU);
        case 0xFU: return (uint8_t)(joy_baud >> 8);
        default:   return 0x00U;
    }
}

void ps1_pad_write32(uint32_t addr, uint32_t val) {
    uint32_t reg = addr & 0x0FU;
    switch (reg) {
        case 0x0U: handle_tx_byte((uint8_t)(val & 0xFFU)); break;
        case 0x8U:
            joy_mode = (uint16_t)(val & 0xFFFFU);
            handle_ctrl_write((uint16_t)(val >> 16));
            break;
        case 0xCU:
            joy_baud = (uint16_t)(val >> 16);
            break;
        default:
            break;
    }
}

void ps1_pad_write16(uint32_t addr, uint16_t val) {
    uint32_t reg = addr & 0x0FU;
    switch (reg) {
        case 0x0U: handle_tx_byte((uint8_t)(val & 0xFFU)); break;
        case 0x8U: joy_mode = val; break;
        case 0xAU: handle_ctrl_write(val); break;
        case 0xEU: joy_baud = val; break;
        default:   break;
    }
}

void ps1_pad_write8(uint32_t addr, uint8_t val) {
    uint32_t reg = addr & 0x0FU;
    switch (reg) {
        case 0x0U: handle_tx_byte(val); break;
        case 0x8U: joy_mode = (uint16_t)((joy_mode & 0xFF00U) | val); break;
        case 0x9U: joy_mode = (uint16_t)((joy_mode & 0x00FFU) | ((uint16_t)val << 8)); break;
        case 0xAU: handle_ctrl_write((uint16_t)((joy_ctrl & 0xFF00U) | val)); break;
        case 0xBU: handle_ctrl_write((uint16_t)((joy_ctrl & 0x00FFU) | ((uint16_t)val << 8))); break;
        case 0xEU: joy_baud = (uint16_t)((joy_baud & 0xFF00U) | val); break;
        case 0xFU: joy_baud = (uint16_t)((joy_baud & 0x00FFU) | ((uint16_t)val << 8)); break;
        default:   break;
    }
}

uint32_t ps1_pad_get_tx_count(void)     { return stat_tx_count; }
uint32_t ps1_pad_get_poll_count(void)   { return stat_poll_count; }
uint16_t ps1_pad_get_buttons_raw(void)  { return last_pressed_mask; }
uint16_t ps1_pad_get_ctrl(void)         { return joy_ctrl; }
