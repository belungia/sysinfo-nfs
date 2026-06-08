#!/usr/bin/env bash
#
# Проверка всего функционала sysinfo_nfs через смонтированную ФС.
#
# Запускать удобнее на той же машине, где крутится сервер, с локальным
# монтированием — тогда проверяются и spawn/kill (видно через pgrep):
#
#   sudo ./sysinfo_nfs -c server.conf            # терминал 1
#   sudo mount -t nfs -o nolock,vers=3,noac 127.0.0.1:/ /mnt
#   sudo tests/test.sh /mnt                       # терминал 2
#
# Аргумент 1 — точка монтирования (по умолчанию /mnt).

MNT="${1:-/mnt}"
pass=0
fail=0

ok()   { printf '  \033[32mOK\033[0m   %s\n' "$1"; pass=$((pass+1)); }
no()   { printf '  \033[31mFAIL\033[0m %s\n' "$1"; fail=$((fail+1)); }
sec()  { printf '\n== %s ==\n' "$1"; }
# check "описание" команда...  — OK, если команда вернула 0
check(){ local d="$1"; shift; if "$@" >/dev/null 2>&1; then ok "$d"; else no "$d"; fi; }

if ! mountpoint -q "$MNT"; then
    echo "ОШИБКА: $MNT не смонтирован. Смонтируй сначала:"
    echo "  sudo mount -t nfs -o nolock,vers=3,noac <ip>:/ $MNT"
    exit 1
fi

# ─────────────────────────────────────────────────────────────────────
sec "1. Базовое: монтирование и корневые каталоги"
check "ФС смонтирована"            mountpoint -q "$MNT"
for d in fs processes users sessions; do
    check "виден каталог /$d"       test -d "$MNT/$d"
done
# протокол реально NFS (а не подмена) — если есть rpcinfo
if command -v rpcinfo >/dev/null; then
    check "rpcinfo видит nfs"       sh -c "rpcinfo -p 127.0.0.1 2>/dev/null | grep -qw nfs"
    check "rpcinfo видит mount"     sh -c "rpcinfo -p 127.0.0.1 2>/dev/null | grep -qw mountd"
fi

# ─────────────────────────────────────────────────────────────────────
sec "2. /users — данные о пользователях"
check "листинг /users непустой"    sh -c "ls -1 '$MNT/users' | grep -q ."
check "есть файл root"             test -e "$MNT/users/root"
check "в root есть поле Name"      sh -c "grep -q '^Name:' '$MNT/users/root'"
check "в root есть Home"           sh -c "grep -q '^Home:' '$MNT/users/root'"
check "в root есть Shell"          sh -c "grep -q '^Shell:' '$MNT/users/root'"
check "в root есть PasswordHash"   sh -c "grep -q '^PasswordHash:' '$MNT/users/root'"

# ─────────────────────────────────────────────────────────────────────
sec "3. /processes — данные о процессах + сверка с реальностью"
check "листинг /processes непустой" sh -c "ls -1 '$MNT/processes' | grep -q ."
check "есть файл процесса 1"        test -e "$MNT/processes/1"
check "в PID 1 есть поле PID"       sh -c "grep -q '^PID:' '$MNT/processes/1'"
check "в PID 1 есть User"           sh -c "grep -q '^User:' '$MNT/processes/1'"
check "в PID 1 есть Cmdline"        sh -c "grep -q '^Cmdline:' '$MNT/processes/1'"
check "в PID 1 есть FDs"            sh -c "grep -q '^FDs:' '$MNT/processes/1'"
# сверка имени процесса 1 с настоящим /proc
real1=$(cat /proc/1/comm 2>/dev/null)
check "имя PID 1 совпадает с /proc" sh -c "grep -q '$real1' '$MNT/processes/1'"

# ─────────────────────────────────────────────────────────────────────
sec "4. /sessions — активные сессии"
if ls -1 "$MNT/sessions" 2>/dev/null | grep -q .; then
    s=$(ls -1 "$MNT/sessions" | head -1)
    check "в сессии $s есть TTY"     sh -c "grep -q '^TTY:' '$MNT/sessions/$s'"
    check "в сессии $s есть Processes" sh -c "grep -q '^Processes:' '$MNT/sessions/$s'"
else
    echo "  (пропуск: активных сессий нет — это нормально, если никто не залогинен в tty)"
fi

# ─────────────────────────────────────────────────────────────────────
sec "5. /fs — чтение реальной ФС сервера"
check "виден /fs/etc"              test -d "$MNT/fs/etc"
check "читается /fs/etc/hostname"  test -s "$MNT/fs/etc/hostname"
# псевдо-ФС: размер 0, но содержимое читается
real_comm=$(cat /proc/1/comm 2>/dev/null)
got_comm=$(cat "$MNT/fs/proc/1/comm" 2>/dev/null)
if [ "$got_comm" = "$real_comm" ]; then ok "/fs/proc/1/comm читается ('$got_comm')";
else no "/fs/proc/1/comm: ждали '$real_comm', получили '$got_comm'"; fi
# симлинк
if [ -L "$MNT/fs/bin" ]; then
    check "/fs/bin — симлинк, readlink работает" sh -c "readlink '$MNT/fs/bin' | grep -q ."
else
    echo "  (пропуск: /bin не симлинк на этой системе)"
fi

# ─────────────────────────────────────────────────────────────────────
sec "6. /fs — запись в реальную ФС (доп. задание 1.1)"
D="$MNT/fs/tmp/sysinfo_test.$$"
sudo rm -rf "$D" 2>/dev/null
check "mkdir каталога"             sudo mkdir "$D"
check "создание файла (запись)"    sh -c "echo hello | sudo tee '$D/a.txt' >/dev/null"
check "содержимое прочиталось"     sh -c "sudo cat '$D/a.txt' | grep -qx hello"
check "дозапись (append)"          sh -c "echo more | sudo tee -a '$D/a.txt' >/dev/null"
check "после append 2 строки"      sh -c "test \$(sudo cat '$D/a.txt' | wc -l) -eq 2"
check "chmod (setattr)"            sudo chmod 600 "$D/a.txt"
check "права стали 600"            sh -c "test \$(stat -c '%a' '$D/a.txt') = 600"
check "rename файла"               sudo mv "$D/a.txt" "$D/b.txt"
check "старого имени нет"          sh -c "! test -e '$D/a.txt'"
# проверка нового имени чувствительна к кэшу клиента (mv делает stat(b.txt)
# заранее и кэширует "нет"); при монтировании без noac может ложно падать
if test -e "$D/b.txt"; then ok "новое имя есть";
else no "новое имя есть (похоже, кэш клиента — перемонтируй с опцией noac)"; fi
check "удаление файла"             sudo rm "$D/b.txt"
check "удаление каталога"          sudo rmdir "$D"
# сверка, что изменения реально в ФС сервера (а не выдумка)
check "изменения реальны (на диске тоже нет)" sh -c "! test -e /tmp/sysinfo_test.$$"

# ─────────────────────────────────────────────────────────────────────
sec "7. /processes — управление процессами (доп. задание 1.2)"
MARK="sleep 31337"
echo "$MARK" | sudo tee "$MNT/processes/spawn" >/dev/null
sleep 0.5
PID=$(pgrep -f "$MARK" | head -1)
if [ -n "$PID" ]; then
    ok "spawn: процесс $PID создан"
    check "процесс виден в /processes"  test -e "$MNT/processes/$PID"
    echo kill | sudo tee "$MNT/processes/$PID" >/dev/null
    sleep 0.5
    if pgrep -f "$MARK" >/dev/null; then no "kill: процесс всё ещё жив"; sudo pkill -f "$MARK";
    else ok "kill: процесс $PID завершён"; fi
else
    no "spawn: процесс не появился (запущен ли тест на машине сервера?)"
fi

# ─────────────────────────────────────────────────────────────────────
printf '\n──────────────────────────\nИТОГО: \033[32m%d OK\033[0m, \033[31m%d FAIL\033[0m\n' "$pass" "$fail"
[ "$fail" -eq 0 ] && echo "Всё работает 🎉" || echo "Есть проблемы — смотри FAIL выше"
exit "$fail"
