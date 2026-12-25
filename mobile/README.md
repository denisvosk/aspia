# Сборка 25 декабря 2026 — Mobile16

Исправлен расчёт отступа экранной клавиатуры в редакторе адресной книги: пустой прямоугольник клавиатуры больше не скрывает форму целиком. Сохранены прежний package ID, подпись и совместимость со старым Host. Версия APK: `2.7.2-mobile.16` (внутренний код 20702016, чтобы Android предложил обновление поверх Mobile15). Локальные проверки пройдены; успешная сборка не заменяет проверку на телефоне.

# Mobile16 — address book editor IME fix (source candidate)

Based on Mobile15, with the same package ID and signing certificate requirement.

- `KeyboardInset` treated an empty keyboard rectangle as a full-window bottom margin.
- It also divided logical window coordinates by display scaling and mixed them with global coordinates.
- The new calculation ignores unknown/floating geometry, respects already-resized windows,
  and preserves 160 logical pixels for navigation during malformed IME transitions.
- Focus scrolling now moves only clipped fields. The master-password gate is unchanged.
- Native regression tests compile and execute the actual production geometry helper.

Run `python mobile/prepare-source.py --output mobile-src`, then
`python mobile/test_mobile16_book_editor.py mobile-src`.
The existing manual `mobile-dev-build.yml` also runs this regression before building.
The owner authorized the Mobile16 ARM64 build on 2026-12-25. CI and device acceptance remain pending.
On this branch, only a change to `mobile/build-request.txt` or the workflow triggers a build;
ordinary source/documentation pushes do not spend build minutes.
On the affected device, check name -> ID -> password -> comment, keyboard hide/Back, rotation,
long ID, floating keyboard, Save/reopen and master-password locking after backgrounding.

## Previous version

# Continuous Android development

The Mobile16 candidate branch is `fix/mobile16-book-editor`; Mobile15 remains the previous baseline.
Use `.github/workflows/mobile-dev-build.yml` for subsequent builds. Old branches remain historical snapshots.
The sole final APK version is `mobile/source-lock.json`; increment it for a new installable release, not for every code or CI fix.

The GitHub-hosted runner is ephemeral. Reuse Qt, vcpkg binary archives, verified Qt Android OpenSSL libraries, Gradle dependencies, and a bounded 1 GiB ccache. Qt and vcpkg are saved as soon as preparation succeeds; the compiler cache is also saved after a later build failure. Cache keys are based on dependencies/toolchain instead of the APK version. No signing keys, credentials or complete build trees are cached. Existing APK validation and Android 12 startup testing remain required.

The first optimized run may still be cold; actual cache hits and performance must be measured. Cache eviction and runner image updates can require rebuilding dependencies.

# Aspia+ Mobile 2.7.2-mobile.15

Android-only follow-up to corrected Mobile14. The option to disable remote desktop wallpaper has been removed from the Android settings. Old saved preferences are ignored when establishing an Android session; both legacy 2.7 and modern configurations request that wallpaper remain enabled. Other visual options, session indicators, authentication and audit are unchanged. No Host, Router, Relay or desktop Client/Console source is changed by this overlay.

This does not repair wallpaper already lost after a previous session, and cannot override independent Windows policy or another client's settings. Live testing on Windows remains necessary. The corrected Mobile14 build was still running when this branch was created.

## Previous version

# Aspia+ Mobile 2.7.2-mobile.14

Android-only follow-up to Mobile13. No changes to desktop Console, Host, Router or Relay.

- The accepted Samsung-style dot popup and its layout are preserved.
- Ё/Ъ use a full-sized, bordered popup on the surrounding window, with blue drag selection, explicit tap selection and no automatic letter on long-hold.
- HID/TXT/BUF: current mode highlighted; dragging highlights the actual target button before release.
- BUF is no longer a hidden draft. Selecting it explicitly requires acknowledgment of clipboard overwrite and the lack of a legacy clipboard ACK. Each typed character (or queued adjacent text batch) uses the existing clipboard protocol followed by a paced physical Ctrl+V, with a 650 ms settling delay and a 250 ms gap after release. No guaranteed nested-session synchronization is claimed. Clipboard disabled/unavailable: do not send a paste. Passwords and commands should not be entered in BUF.
- Physical shortcuts and special keys retain the existing queue. Pending clipboard actions are cancelled on app backgrounding, keyboard close, mode change, remote touch or session transition.
- KeyBar Paste uses the same clipboard path in BUF; HID and TXT retain their existing Unicode paste behavior.

Source candidate only; CI and real-device acceptance required. Successful CI does not prove clipboard delivery on original 2.7 Hosts. Signed APK not produced by this commit.

## Previous version
# Aspia+ Mobile 2.7.2-mobile.13 — Samsung-style key popups

Source candidate based on Mobile12, without changes to Windows components, Router, Relay or input transport.

- Dot short tap: period. Long hold: five columns and three row-heights, with two selectable rows separated by an empty middle row.
- Top row: `: ^ % $ #`; bottom row: `@ ' ! ? ,`. Colon replaces the Samsung pencil/customization icon. The comma cell is aligned directly above the period.
- Hold and slide, release over a symbol to choose it. The Mobile12 stationary hold/release shortcut for comma is retained; release outside the menu cancels.
- In Russian layout, long hold Е or Ь opens a visible popup showing ё/Ё or ъ/Ъ according to Shift. No automatic insertion. Slide onto the alternative or release on the original key and explicitly tap the visible choice. Short taps enter ordinary Е/Ь.
- Popups do not take focus, are dismissed by other keys, closing the keyboard or resizing. One-shot Shift is consumed only after an alternative letter is selected.
- HID/TXT/BUF, key bar, keyboard layout and existing transport code are unchanged.

Build uses `mobile/prepare-source.py` and `.github/workflows/mobile-v13-build.yml`.
The source checks and Android startup smoke test do not replace real-device testing.
No signed APK or stable release is implied by this source candidate.

## Previous base: Mobile12

# Aspia+ Mobile 2.7.2-mobile.12 — три режима ввода и удержание точки

**Экспериментальная Android-сборка**, основана на Mobile 11. Настольные
Host/Client/Console, Router и Relay и их протоколы не изменены.

### Нижний ряд Samsung-подобной клавиатуры

`!#1 | HID/TXT/BUF | ‹ Русский › | . | Enter`

- Небольшая клавиша **слева от пробела**, на месте запятой. **Удержание 500 мс**
  открывает меню HID/TXT/BUF; выбор отдельным нажатием на пункт или жестом
  удержать–сдвинуть–отпустить. **Короткое касание не меняет режим**.
  Клавиши и высота самой клавиатуры не увеличены.
- **HID** по умолчанию: упорядоченные физические USB скан-коды (тайминг 32+6 мс
  из Mobile 11). Реальный язык ввода определяется удалённой Windows/Linux.
  Для вложенных Aspia/RDP/AnyDesk это самый подходящий режим.
- **TXT**: символы отправляются через оригинальный `TextEvent`; не зависят
  от раскладки Windows, но могут игнорироваться вложенными удалёнными
  клиентами (Windows `VK_PACKET`).
- **BUF**: нажатия накапливают локальный черновик до 4096 символов.
  Короткое нажатие **BUF** при непустом черновике открывает подтверждение
  отправки черновика, **но не переключает режим**:
  «Передать в буфер» / «Удалить черновик» / «Продолжить набор».
  При подтверждении отправляется clipboard event по уже существующему
  каналу, **не автоматическое Ctrl+V**. После синхронизации пользователь
  сам нажимает Ctrl+V в нужной удалённой системе. Исходный буфер
  Windows/Android при синхронизации может быть перезаписан — об этом
  выдаётся явное предупреждение. Сохранность/восстановление старых
  форматов буфера не обещается. Для паролей этот режим не рекомендуется.
- **Точка**: короткое нажатие вводит `.`; удержание около 460 мс
  открывает панель частых символов, в том числе **запятую**.
  Можно вести палец над символами, отпустить для выбора. По умолчанию
  удержание и отпускание без движения выбирает запятую. Панель не
  перехватывает фокус и не вызывает системную клавиатуру.
- **Ё/Ъ**: старые удержания Е/Ь сохранены. В HID Ё использует USB usage
  `0x070035` (grave/tilde, слева от 1), Ъ — `0x070030` (right bracket).
  Реальный символ зависит от раскладки Windows/Linux.
- Настоящий Ctrl+C и Ctrl+V в нижней ленте по-прежнему работают с обычным
  буфером удалённой машины; команда «Вставить» отдельно читает Android
  буфер и использует `TextEvent`.
- Пиктограммы Shift/Backspace, трёхрежимный Shift, размер букв, масштаб,
  жесты и конфигурация Host остаются как в Mobile11.

### Ограничения и тестирование

Зелёный CI означает только успешную компиляцию, проверки исходников
и запуск в эмуляторе Android12. Реальный тест точного выбора запятой
при удержании, HID Ё/Ъ, BUF-синхронизации через вложенные терминалы
и сохранения обычного Ctrl+C обязателен перед стабильным релизом.

В репозитории остались релиз Preview25 (Windows + Mobile9), черновики
и проверенная подписанная Mobile11. Mobile12 в публичный релиз не
помещать до проверки пользователем.

Файл исходника Overlay: `mobile/mobile12-input-modes.py`.
GitHub Actions: `.github/workflows/mobile-v12-build.yml`.
