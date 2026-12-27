VOLTER STRIKE — СЕРВЕР ДЛЯ ВСЕХ, 24/7 (твой ПК может быть выключен)
=====================================================================

Сервер, запущенный на твоём компьютере, живёт, пока включён компьютер.
Чтобы игра работала у всех и всегда, сервер ставят на VPS — маленький
компьютер в дата-центре, который никогда не выключается. Ты запускаешь
его один раз, и у всех игроков (Windows, macOS, браузер, Яндекс Игры)
онлайн включён автоматически.

ЧТО НУЖНО
---------
1. VPS с Ubuntu 22.04 / 24.04 или Debian 12. Хватает самого дешёвого
   тарифа: 1 ядро, 1 ГБ памяти, 10 ГБ диска. Подойдёт любой хостинг
   (Timeweb Cloud, Selectel, REG.RU, Beget, Aeza, Hetzner и т.д.;
   бесплатный вариант — Oracle Cloud Always Free, если его дают в
   твоём регионе).
2. Домен — нужен для HTTPS. Без HTTPS не будет онлайна на Яндекс Играх
   и на других https-сайтах (браузер запрещает такие подключения).
   Бесплатно: duckdns.org -> войти -> придумать имя (например
   volterstrike.duckdns.org) -> вписать IP своего VPS -> update ip.
   Или свой домен .ru: в настройках DNS сделать A-запись на IP VPS.

УСТАНОВКА (10 минут)
--------------------
1. Скопируй папку VolterStrike_Server на VPS, например в /root/
   Windows: программа WinSCP (протокол SFTP, адрес = IP VPS, логин root
   и пароль из письма хостинга) — просто перетащи папку.
2. Подключись к VPS: в Windows открой PowerShell и введи
       ssh root@IP_ТВОЕГО_VPS
3. Выполни (подставь свой домен):
       cd /root/VolterStrike_Server/deploy
       sudo bash install_ubuntu.sh volterstrike.duckdns.org
   Без домена (только Windows/macOS и браузер по http):
       sudo bash install_ubuntu.sh
4. В конце скрипт напишет «VOLTER STRIKE SERVER: RUNNING» и адреса.

Скрипт сам: ставит компилятор, собирает сервер, делает службу systemd
(сервер работает круглосуточно, сам запускается после перезагрузки VPS
и сам перезапускается, если упадёт), открывает порты в фаерволе, ставит
Caddy и бесплатный сертификат HTTPS (Let's Encrypt) для домена, вписывает
адрес сервера в браузерную версию и собирает архив для Яндекс Игр.

Если у хостинга есть свой фаервол в панели (например Oracle Cloud —
Security List), открой там порты TCP 80, 443 и 8080.

КАК ИГРОКИ ПОПАДАЮТ НА СЕРВЕР
-----------------------------
Windows:  файл server.txt рядом с VolterStrike.exe — одна строка с адресом:
              volterstrike.duckdns.org
          Положи этот server.txt в архив, который раздаёшь, — и у всех
          игроков быстрый матч, аккаунты и онлайн сразу идут на твой сервер.
macOS:    такой же server.txt рядом с «Volter Strike.app».
Браузер:  просто дай ссылку  https://volterstrike.duckdns.org
          (сервер сам отдаёт игру, адрес уже вшит).
Яндекс:   скачай готовый архив
              https://volterstrike.duckdns.org/VolterStrike_Yandex.zip
          и загрузи его в консоли разработчика Яндекс Игр. Адрес сервера
          уже внутри. Собрать вручную:
              python3 make_yandex.py VolterStrike.html https://ДОМЕН
Любая версия: PLAY ONLINE -> SERVER ADDRESS -> CONNECT (вручную).

Windows-версия общается с сервером напрямую через порт 8080 (без HTTPS),
браузер и Яндекс — через https://ДОМЕН (Caddy передаёт всё на 8080).
Поэтому в server.txt пишется просто домен, без https://.

УПРАВЛЕНИЕ
----------
Лог в реальном времени:   journalctl -u volterstrike -f
Перезапуск:               systemctl restart volterstrike
Остановить:               systemctl stop volterstrike
Статус:                   systemctl status volterstrike
Аккаунты игроков:         /opt/volterstrike/data/accounts.txt
Обновить игру/сервер:     скопируй новую папку VolterStrike_Server и
                          снова запусти install_ubuntu.sh (аккаунты
                          останутся).
Перенести аккаунты с ПК:  положи свой accounts.txt рядом с vs_server.c
                          перед первым запуском скрипта.

DOCKER (вместо скрипта)
-----------------------
    cd VolterStrike_Server
    docker compose -f deploy/docker-compose.yml up -d --build
Сервер на порту 8080, аккаунты в deploy/data. HTTPS — отдельно
(Caddy / nginx перед ним), как в install_ubuntu.sh.

РУЧНОЙ ЗАПУСК (любой Linux)
---------------------------
    gcc -O2 -o vs_server vs_server.c
    ./vs_server --public --port 8080 --data ./data
--public  — режим интернет-сервера: без браузера и без вопросов,
            работает, даже если рядом нет VolterStrike.html.

БЕЗОПАСНОСТЬ
------------
- Поменяй пароль root или зайди по SSH-ключу.
- Скрипт включает фаервол ufw: открыты только SSH, 8080, 80, 443.
- Сервер работает от отдельного пользователя volter без прав root.
