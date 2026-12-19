# Пип — питомец в брелоке

Пип живёт в круглом брелоке с экраном: смотрит на тебя, радуется, обижается, засыпает, просит погулять и поесть.
Ещё он показывает уведомления с iPhone, управляет музыкой, бывает бейджем, QR-визиткой, пультом для презентаций,
шумомером, и в нём есть мини-игры.

*English below.*

## Pip AI — экспериментальная ветка проекта (v0.5.0)

Это форк оригинального Pip-KeyPet от David Novikov / NovikovVisuals. Оригинальная лицензия MIT и авторство сохранены.

[Открыть WASM-симулятор форка](https://vasyakim2008-rgb.github.io/Pip-KeyPet/). В меню самого Пипа выбери **Настройки**: там находятся стиль, Bluetooth, Wi-Fi, нейросеть, распознавание, голос, личность и сведения о версии. Нижняя кнопка корпуса возвращает назад.

- В симуляторе есть деморежим без ключа, Web Speech API и системные голоса браузера. Поддержка речи зависит от браузера и доступности его речевого сервиса.
- Для DeepSeek, OpenAI, Gemini (совместимый endpoint) или пользовательского OpenAI-совместимого API вводи модель, URL и ключ в разделе «Нейросеть». Запросы могут блокироваться CORS. Не вводи основной или долгоживущий секретный ключ на публичной странице: для реального использования нужен доверенный прокси или ограниченный тестовый ключ. Ключ не сохраняется в localStorage.
- На ESP32 меню компилируется из того же LVGL-кода. В разделе **Настройки → Wi-Fi** можно включить радио 2,4 ГГц, найти сети, ввести пароль, проверить IP и RSSI, выключить Wi-Fi или забыть сеть. Поддерживаются открытые сети и WPA/WPA2/WPA3 Personal (не enterprise, OWE и captive portal). Последняя успешно подключённая сеть хранится в NVS и восстанавливается после включения; отдельного шифрования NVS в этой экспериментальной сборке нет. При потере связи повторная попытка выполняется каждые 15 секунд.
- В WASM и desktop симуляторе Wi-Fi намеренно имитируется: тестовый адрес 192.0.2.10, тестовые SSID, пароль не сохраняется. Для Pip Demo введи любой тестовый пароль длиной 8–63 ASCII-символа; Guest Demo открытая. Не вводи реальные пароли в симулятор.
- Сетевые AI/STT/TTS на плате и постоянное хранение остальных новых настроек ещё не реализованы. Wi-Fi нужно проверить на физической плате до использования.

## Веб-прошивальщик форка

[Pip Flasher](https://vasyakim2008-rgb.github.io/Pip-KeyPet/flash.html) — установка экспериментальной прошивки именно для Waveshare ESP32-S3-Touch-AMOLED-1.75C (32 МБ flash). На компьютере используется Web Serial, на Android Chrome — экспериментальный WebUSB через web-serial-polyfill. Для телефона нужен OTG и кабель передачи данных. Физическая совместимость Android пока не проверена.

Workflow [Publish Pip Simulator](https://github.com/vasyakim2008-rgb/Pip-KeyPet/actions/workflows/pages.yml) собирает прошивку из того же коммита, что и симулятор, и публикует отдельные сегменты по адресам ESP-IDF с SHA-256. При ошибке сборки кнопка прошивки недоступна. Перед записью проверяются тип чипа и размер flash; полное стирание отключено, но сохранность данных при смене разметки не гарантируется. После записи проверяется MD5. Автономный AI на плате ещё не реализован.

## Что нужно

- **Брелок Waveshare ESP32-S3-Touch-AMOLED-1.75C** (продаётся на AliExpress, Amazon и у Waveshare).
- **Кабель USB-C**, который передаёт данные (не «только для зарядки»).
- **Компьютер** с Windows, macOS или Linux и браузер **Google Chrome** или **Microsoft Edge**.

## Как прошить своего Пипа (3 шага)

**Самый простой путь:** открой в Chrome или Edge **https://novikovvisuals.github.io/Pip-KeyPet/**, подключи брелок
кабелем, нажми «Подключить по кабелю», затем вкладка **«Прошить / обновить»** → **«Прошить»**. Ничего скачивать не надо.

Без интернета — так:

1. **Скачай Пипа.** На этой странице нажми зелёную кнопку **Code → Download ZIP** и распакуй архив.
2. **Открой панель.** В распакованной папке дважды щёлкни файл для своей системы:
   - Windows — **`Pip-Windows.bat`**
   - macOS — **`Pip-Mac.command`** (если Mac не даёт открыть: правый клик → «Открыть» → «Открыть»)
   - Linux — **`Pip-Linux.sh`**

   Откроется панель Пипа в браузере.
3. **Прошей.** Подключи брелок кабелем, открой вкладку **«Прошить / обновить»**, нажми **«Прошить»**
   и выбери в списке **USB JTAG/serial**. Через минуту Пип проснётся.

Дальше на вкладке **«Настройки»** впиши своё имя для бейджа и свои ссылки для QR, выбери, через сколько Пип будет
засыпать, и включи или выключи то, что нужно. Всё сохраняется в самом брелоке.

**iPhone:** Настройки → Bluetooth → Pip, затем подтверди код на брелоке верхней кнопкой. Разреши показывать
уведомления, когда iPhone спросит.

## Если что-то не так

- **Брелок не виден в списке.** Попробуй другой кабель или другой USB-порт. На Linux один раз выполни
  `sudo usermod -aG dialout $USER` и перезайди в систему.
- **Прошивка не начинается.** Зажми нижнюю кнопку брелока, коротко нажми верхнюю и отпусти нижнюю — брелок войдёт в
  режим прошивки. Нажми «Прошить» ещё раз.
- **Страница пишет, что браузер не подходит.** Открой её в Chrome или Edge: Safari и Firefox не умеют работать с USB.
- **Батарея быстро садится.** В настройках поставь «засыпать через 15–30 секунд»: экран и рисование лица — почти весь
  расход.

## Что умеет Пип

- **Характер:** около 45 эмоций; настроение складывается из еды, сна, игр, внимания и прогулок, времени суток и того,
  что с ним происходит. Гладь его, тряси, переворачивай экраном вниз, дуй на него, знакомь с людьми (нижняя кнопка).
- **Приложения:** часы, уход за Пипом, Quick QR, шумомер, бейдж, таймер, секундомер, фонарик, стиль, Bluetooth,
  уведомления, музыка, камера (кнопка спуска для iPhone), пульт для презентаций (листание, указка, скролл,
  перетаскивание) и игры: шарик, бесконечные крестики-нолики, шар-восьмёрка, монетка, кубик, лабиринт.
- **Энергосбережение:** засыпает сам, просыпается от касания, кнопки, если взять в руку, и при уведомлении.
- **Приватность:** уведомления по умолчанию скрыты до открытия; коды, пароли и банки не хранятся вообще.

## Для разработчиков

`ui/` — переносимый C + LVGL 9.5, общий для трёх сборок: прошивки (ESP-IDF 5.5), симулятора в браузере и
консольного рекордера с проверками. Подробности — в [CLAUDE.md](CLAUDE.md).

```
git submodule update --init                                     # LVGL
cmake -S sim -B build -G Ninja && cmake --build build && python3 sim/check.py   # симулятор и проверки
emcmake cmake -S sim -B build-web -G Ninja && cmake --build build-web && python3 sim/serve.py   # веб-симулятор
. ~/esp/esp-idf/export.sh && firmware/flash.sh                  # своя сборка на плату, с логом
tools/release.sh                                                # прошивка для панели: docs/firmware/firmware.js
```

Панель — это `docs/index.html` (настройки и прошивка, Web Serial и Web Bluetooth прямо из браузера) и
`docs/debug.html` (дерево эмоций, история, показ эмоций, ручки правил, режим разработчика).

---

## English

**Pip** is a pet living in a round keychain (Waveshare ESP32-S3-Touch-AMOLED-1.75C). Easiest: open
**https://novikovvisuals.github.io/Pip-KeyPet/** in Chrome or Edge. Offline: download this
repository as a ZIP, unzip, double-click `Pip-Windows.bat`, `Pip-Mac.command` or `Pip-Linux.sh`, plug the keychain in
with a USB-C data cable, open **«Прошить / обновить»** (Flash / update) and press **«Прошить»** (Flash), choosing
**USB JTAG/serial**. Chrome or Edge is required (Web Serial). Settings — your badge name, your QR links, sleep timer,
brightness, sounds and reactions — are on the **«Настройки»** (Settings) tab and are stored on the keychain.

**Pip AI fork (experimental):** the [fork's WASM simulator](https://vasyakim2008-rgb.github.io/Pip-KeyPet/) adds an on-device-style Settings group with browser speech, voice and OpenAI-compatible API configuration. The physical ESP32 network/AI backend and persistent assistant settings are not implemented yet. Do not put secret keys in the repository or use long-lived credentials on a public simulator.

## Лицензия / License

MIT — см. [LICENSE](LICENSE).

## Благодарности / Credits

[LVGL](https://lvgl.io) (MIT), [esptool-js](https://github.com/espressif/esptool-js) (Apache-2.0),
шрифты JetBrains Mono и IBM Plex Mono (SIL OFL), иконки [Font Awesome Free](https://fontawesome.com) (SIL OFL / CC BY 4.0).
