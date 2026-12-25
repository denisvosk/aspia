# Изменения сборки Aspia+ 2.7.2 от 25 декабря 2026

Номер Windows-приложений остаётся **2.7.2**. Новую сборку отличают номер preview, исходный коммит и контрольные суммы файлов.

- В адресной книге Console добавлены локальные IPv4, фактическое имя компьютера, ручная галочка и состояние сеанса Windows.
- Галочка сохраняется с адресной книгой и не зависит от статуса онлайн.
- Для IP и состояния Windows нужны новые Console, Router и Host; Relay остаётся прежним.
- Host передаёт сведения каждые 15 секунд, Console показывает снимок при опросе. Данные старше 45 секунд Router не выдаёт как актуальные.
- На старых компонентах и при прямом опросе IP неподдерживаемые поля показывают «Нет данных».
- Состояние Windows относится к сеансу за конкретным Host ID, включая отдельные RDP ID.

Сборка запрошена владельцем. Локальная проверка протокола пройдена; результаты Windows CI, установки и живой проверки должны оцениваться отдельно. Никаких автоматических обновлений на рабочих ПК эта сборка не запускает. Уже установленная 2.7.2 обновляется вручную; номер версии намеренно не повышен.

Android выпускается отдельно как **2.7.2-mobile.16**: исправлен чёрный экран при появлении клавиатуры в редакторе книги. Требуется проверка на телефоне после установки.

# Address-book details and checklist (2.7.2 source candidate)

The Console address-book table adds local IPv4 addresses, the actual computer name,
a manual checkbox, and the Windows session state. Column visibility remains available
in the existing table-header menu. Russian labels are included.

The checkbox is an operator's note, independent of online state. It is stored inside
the address book when the book is saved; changing it marks the book as modified.
It survives entry edits and reopening the saved book. It is not a centrally shared task status.

## Data and compatibility

- Update Console, Router, and Windows Host for all fields. Relay is unchanged.
- Host reports immediately after receiving its ID and every 15 seconds thereafter,
  only if Router advertises the new capability. No new listener or port is introduced.
- Router accepts reports only for IDs owned by that authenticated Host connection.
  It retains them in memory for that connection, discards reports older than 45 seconds,
  and supplies the authenticated computer name and actual online state itself.
- A Console status poll displays the latest available report. This is a snapshot,
  not a continuously refreshed presence indicator. The Windows-state tooltip gives
  the poll time and report age. Poll again after locking, signing out, or changing networks.
- Local IP lists assigned, non-loopback IPv4 addresses, including VPN interfaces;
  it does not imply which interface currently carries traffic. IPv6 is not shown.
- Windows state refers to the Windows session behind this particular Host ID,
  including separate RDP session IDs. It distinguishes signed out, unlocked, locked,
  disconnected user session, and unknown. No Windows username or password is sent.
- Old Router/Host versions and direct-IP probes continue their existing online check.
  Unsupported details show "No data", never a guessed unlocked state. An updated Router
  can supply the computer name for older Hosts even without their new status report.
- Existing field numbers and authentication/access rules are unchanged. Additional
  metadata is visible to the same authenticated Router clients that can poll those IDs.
  This does not add a new per-Host authorization scheme.

## Validation and remaining acceptance

`python -m pip install grpcio-tools` then `python ci/test-live-status-wire.py`
validates the complete protocol schema, old-reader field compatibility, unknown defaults,
report round trips, and checklist serialization. This is not a Windows C++ build or an
end-to-end fleet test. Windows compilation, MSI upgrade checks and live acceptance remain pending.

Before deployment: save/reopen a marked book; edit and unmark an entry; poll a new and an old
Host; lock/unlock/sign out; check a separate RDP ID; disconnect a Host; verify direct-IP
entries show no invented details. Check the actual desktop and MikroTik interface addresses.
Allow one reporting interval before judging a changed state, then poll again.

The existing Windows workflow creates a new draft preview using its workflow run number,
with both x86 and x64 build, test, upgrade and package gates. The new status notes must
accompany that draft. Actions execution remains subject to separate approval; no update
feed or installed service was changed by this source candidate.
