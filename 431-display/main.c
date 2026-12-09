#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "api/api.h"
#include "api-callbacks.h"
#include "platform/platform.h"
#include "middleware/middleware.h"
#include "ui/ui.h"

int main(void)
{
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    gpio_put(PICO_DEFAULT_LED_PIN, true);

    // Initialize USB in the executable, not the platform library.
    if (!stdio_usb_init())
    {
        while (1)
        {
            gpio_put(PICO_DEFAULT_LED_PIN, false);
            sleep_ms(80);
            gpio_put(PICO_DEFAULT_LED_PIN, true);
            sleep_ms(80);
        }
    }

    // Let USB enumerate before starting the display, as in the diagnostic.
    for (unsigned i = 0; i < 20; ++i)
        (void)getchar_timeout_us(100000);

    pif_t *pif = platform_init();
    middleware_t *middleware = middleware_init(pif);
    if (api_init(middleware))
    {
        ui_bands(&middleware->display);
        ui_es(&middleware->display);
    }

    stdio_text_protocol_init();
    gpio_put(PICO_DEFAULT_LED_PIN, false);

    while (1)
    {
        bool invalid_quotes;
        const command_t *command = stdio_text_protocol_handle_quoted(&invalid_quotes);
        if (command != NULL)
            api_handle(command);
        else if (invalid_quotes)
            puts("ERR_ARGS");
    }
}
