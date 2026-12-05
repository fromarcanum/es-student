#include "api/api-commands.h"
#include "logic.h"
#include "bme280-driver.h"
#include "platform/platform.h"

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static platform_bme_bus_t bus = {.address = 0x76};
static uint32_t period_ms;
static uint64_t next_poll_us;
static bool telemetry_needs_init = true;

static bme280_t sensor = {
    .interface = &bus,
    .read = platform_bme_read,
    .write = platform_bme_write,
    .time_us = platform_time_us,
    .log = platform_bme_log,
};

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool read_byte(const char *text, uint8_t *byte)
{
    if (text == NULL || strlen(text) != 4 || text[0] != '0' || text[1] != 'x')
        return false;
    int high = hex_digit(text[2]);
    int low = hex_digit(text[3]);
    if (high < 0 || low < 0)
        return false;
    *byte = (uint8_t)(high * 16 + low);
    return true;
}

static bool read_decimal(const char *text, uint32_t max, uint32_t *value)
{
    if (text == NULL || *text == '+' || *text == '-')
        return false;
    char *end;
    errno = 0;
    unsigned long result = strtoul(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE || result > max)
        return false;
    *value = (uint32_t)result;
    return true;
}

static const char *status_name(bme280_status_t status)
{
    static const char *const names[] = {
        [BME280_OK] = "BME280_OK",
        [BME280_BAD_ARGUMENT] = "BME280_BAD_ARGUMENT",
        [BME280_IO_ERROR] = "BME280_IO_ERROR",
        [BME280_WRONG_DEVICE] = "BME280_WRONG_DEVICE",
        [BME280_TIMEOUT] = "BME280_TIMEOUT",
        [BME280_UNIMPLEMENTED] = "BME280_UNIMPLEMENTED",
        [BME280_NOT_INITIALIZED] = "BME280_NOT_INITIALIZED",
    };
    return status < sizeof(names) / sizeof(names[0]) ? names[status] : "BME280_BAD_ARGUMENT";
}

static void bme_init(const command_t *command)
{
    uint8_t address;
    if (command->argc > 1 ||
        (command->argc == 1 && (!read_byte(command->argv[0], &address) ||
                                (address != 0x76 && address != 0x77))))
    {
        puts("BME280_BAD_ARGUMENT");
        return;
    }
    if (command->argc == 1)
        bus.address = address;
    bme280_status_t status = bme280_init(&sensor);
    telemetry_needs_init = status != BME280_OK;
    puts(status_name(status));
}

static void bme_id(const command_t *command)
{
    if (command->argc != 0)
    {
        puts("BME280_BAD_ARGUMENT");
        return;
    }
    puts(status_name(bme280_check_id(&sensor)));
}

static void read_regs(const command_t *command)
{
    uint8_t reg;
    uint32_t length;
    if (command->argc != 2 || !read_byte(command->argv[0], &reg) ||
        !read_decimal(command->argv[1], 0x100u - (uint32_t)reg, &length) ||
        length == 0)
    {
        puts("BME280_BAD_ARGUMENT");
        return;
    }

    uint8_t buffer[256];
    bme280_status_t status = bme280_read_reg(&sensor, reg, buffer, (size_t)length);
    printf("%s", status_name(status));
    if (status == BME280_OK)
    {
        for (uint32_t i = 0; i < length; ++i)
            printf(" 0x%02X", buffer[i]);
    }
    puts("");
}


static void write_reg(const command_t *command)
{
    uint8_t reg, value;
    if (command->argc != 2 || !read_byte(command->argv[0], &reg) ||
        !read_byte(command->argv[1], &value))
    {
        puts("BME280_BAD_ARGUMENT");
        return;
    }
    puts(status_name(bme280_write_reg(&sensor, reg, value)));
}

static void bme_raw(const command_t *command)
{
    if (command->argc != 0)
    {
        puts("BME280_BAD_ARGUMENT");
        return;
    }
    bme280_raw_t raw;
    bme280_status_t status = bme280_measure_raw(&sensor, &raw);
    printf("%s", status_name(status));
    if (status == BME280_OK)
        printf(" %" PRIu32 " %" PRIu32 " %" PRIu16,
               raw.temperature, raw.pressure, raw.humidity);
    puts("");
}

static void print_sample(bme280_status_t status, const bme280_sample_t *sample)
{
    printf("%s", status_name(status));
    if (status == BME280_OK)
    {
        int32_t t = sample->temperature_centi_c;
        uint32_t magnitude = (uint32_t)(t < 0 ? -(int64_t)t : t);
        uint32_t h = sample->humidity_milli_pct;

        printf(" %s%" PRIu32 ".%02" PRIu32 " °C, %" PRIu32
               " Pa, %" PRIu32 ".%03" PRIu32 " %%RH",
               t < 0 ? "-" : "", magnitude / 100, magnitude % 100,
               sample->pressure_pa, h / 1000, h % 1000);
    }
    puts("");
}

static void measure(const command_t *command)
{
    if (command->argc != 0)
    {
        puts("BME280_BAD_ARGUMENT");
        return;
    }
    bme280_sample_t sample;
    bme280_status_t status = bme280_measure(&sensor, &sample);
    print_sample(status, &sample);
}


static void bme_tm(const command_t *command)
{
    uint32_t requested;
    if (command->argc != 1 ||
        !read_decimal(command->argv[0], UINT32_MAX, &requested))
    {
        puts("BME280_BAD_ARGUMENT");
        return;
    }
    period_ms = requested;
    next_poll_us = platform_time_us(NULL) + (uint64_t)period_ms * 1000;
    puts("BME280_OK");
}

void logic_handle(void)
{
    if (period_ms == 0)
        return;

    uint64_t now = platform_time_us(NULL);
    if (now < next_poll_us)
        return;

    // Set the deadline before attempting I2C operations.
    next_poll_us = now + (uint64_t)period_ms * 1000;

    bme280_status_t status = BME280_OK;
    if (telemetry_needs_init)
        status = bme280_init(&sensor);

    bme280_sample_t sample = {0};
    if (status == BME280_OK)
        status = bme280_measure(&sensor, &sample);

    telemetry_needs_init = status != BME280_OK;
    printf("TM ");
    print_sample(status, &sample);
}

const api_command_t api_commands[] = {
    {"bme_init", "[address]", bme_init},
    {"bme_id", "check chip ID", bme_id},
    {"read_regs", "<register> <count>", read_regs},
    {"write_reg", "<register> <value>", write_reg},
    {"bme_raw", "raw T, P and H", bme_raw},
    {"measure", "T, P and H", measure},
    {"bme_tm", "<period_ms>", bme_tm},
};
const uint32_t api_command_count = sizeof api_commands / sizeof api_commands[0];
