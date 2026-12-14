# Сторонние компоненты esp32-panel

[Apache License 2.0](LICENSE) применяется к собственному коду проекта.
Сведения об авторстве приведены в [NOTICE](NOTICE). Версии прямых
зависимостей зафиксированы в [dependencies.lock](dependencies.lock).

## Inter

Copyright (c) 2016 The Inter Project Authors (https://github.com/rsms/inter)

В `main/fonts/` хранятся Inter Light, Regular и SemiBold. При распространении
шрифтов сохраняйте авторские уведомления и полный текст
[SIL Open Font License 1.1](main/fonts/OFL-Inter.txt).

## LVGL 9.2.2

[Текст из LICENCE.txt версии 9.2.2](https://github.com/lvgl/lvgl/blob/v9.2.2/LICENCE.txt)

```text
MIT licence
Copyright (c) 2021 LVGL Kft

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the “Software”), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED “AS IS”, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

## ESP-IDF 5.5.6

Основной код Espressif Systems распространяется по
[Apache License 2.0](https://github.com/espressif/esp-idf/blob/v5.5.6/LICENSE).
Текст лицензии прилагается в [LICENSE](LICENSE). В SDK входят компоненты
со своими условиями. Их набор зависит от цели и конфигурации сборки.

## esp_jpeg 1.3.2 и TJpgDec

[Версия в реестре](https://components.espressif.com/components/espressif/esp_jpeg/versions/1.3.2/readme) ·
[Исходники и лицензия](https://github.com/espressif/idf-extra-components/tree/d9d4f733b89389576fe7e5f58ffc321b81468b37/esp_jpeg)

Обвязка jpeg_decoder.c — SPDX-FileCopyrightText: 2015-2025 Espressif Systems (Shanghai) CO LTD.
Лицензия [Apache-2.0](LICENSE). В зависимости от CONFIG_JD_USE_ROM используется
декодер из ROM или исходники TJpgDec. Отдельное уведомление
[из tjpgd.c](https://github.com/espressif/idf-extra-components/blob/d9d4f733b89389576fe7e5f58ffc321b81468b37/esp_jpeg/tjpgd/tjpgd.c) приведено ниже.

```text
/*----------------------------------------------------------------------------/
/ TJpgDec - Tiny JPEG Decompressor R0.03                      (C)ChaN, 2021
/-----------------------------------------------------------------------------/
/ The TJpgDec is a generic JPEG decompressor module for tiny embedded systems.
/ This is a free software that opened for education, research and commercial
/  developments under license policy of following terms.
/
/  Copyright (C) 2021, ChaN, all right reserved.
/
/ * The TJpgDec module is a free software and there is NO WARRANTY.
/ * No restriction on use. You can use, modify and redistribute it for
/   personal, non-profit or commercial products UNDER YOUR RESPONSIBILITY.
/ * Redistributions of source code must retain the above copyright notice.
/
/-----------------------------------------------------------------------------/
```

## Перед распространением образа

Передавайте архив уведомлений из `release/` вместе с соответствующим
`.bin` или приложите его к документации поставки. Сравните состав образа
с картой компоновки, конфигурацией SDK и списком компонентов сборки.
Автоматический сбор отдельных файлов лицензий не охватывает все условия,
встроенные в исходный код. Проверьте их отдельно при смене зависимостей.
