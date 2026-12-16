# Руководство по сборке, настройке и запуску `mltcast-compute`

`mltcast-compute` — распределенный вычислительный узел сверхмалых задержек на C++20, работающий поверх протокола **UDP/IP Multicast** в среде **Linux PREEMPT_RT**.

---

## 1. Требования к окружению

* **ОС:** Ubuntu / Debian Linux с ядром реального времени (`PREEMPT_RT`).
* **Компилятор:** `g++` с поддержкой стандарта **C++20** (GCC 10+).
* **Сеть:** выделенный гигабитный сегмент Ethernet (`1000Mb/s Full Duplex`) без маршрутизатора по умолчанию между узлами кластера.
* **Права доступа:** права суперпользователя (`sudo`) для применения настроек `PREEMPT_RT` (`SCHED_FIFO`, `mlockall`, `/dev/cpu_dma_latency`, `ethtool`).

---

## 2. Сборка проекта

Перейдите в каталог проекта на узле и выполните сборку:

```bash
cd ~/og_cast
make clean && make
```

Компиляция выполняется с флагами `-std=c++20 -O3 -march=native -Wall -Wextra -Wpedantic -Werror -pthread`. В результате в каталоге появится исполняемый файл `mcast_node`.

*(Опционально)* Для отладочной сборки с сохранением символов и указателей кадров стека (для разбора дампов `./core` в `gdb`):

```bash
g++ -std=c++20 -g -O0 -fno-omit-frame-pointer -pthread main.cpp -o mcast_node_debug
```

---

## 3. Подготовка ОС и сети на каждом узле

Для достижения детерминированных задержек (< 200 мкс) перед запуском необходимо настроить ядро и сетевой интерфейс на **всех** компьютерах кластера.

### 3.1. Параметры загрузки ядра (GRUB)

1. Откройте `/etc/default/grub` и добавьте в `GRUB_CMDLINE_LINUX_DEFAULT` параметры изоляции рабочего ядра (пример для 2-ядерного CPU, где `CPU 0` — системный и сетевой, `CPU 1` — вычислительный):
   ```text
   isolcpus=1 nohz_full=1 rcu_nocbs=1 irqaffinity=0 pcie_aspm=off mitigations=off
   ```
2. Обновите конфигурацию загрузчика и перезагрузите ПК:
   ```bash
   sudo update-grub && sudo reboot
   ```
3. *(Опционально)* Отключите фоновые службы, способные задерживать старт или вмешиваться в частоту CPU:
   ```bash
   sudo systemctl disable --now systemd-networkd-wait-online.service thermald.service
   sudo systemctl mask systemd-networkd-wait-online.service
   ```

### 3.2. Настройка сетевого интерфейса и IRQ

Перед каждым сеансом измерений (после перезагрузки ПК) запустите скрипт `tune_rt.sh`, указав имя сетевого интерфейса кластера (например, `enp1s0f0`):

```bash
chmod +x tune_rt.sh
sudo ./tune_rt.sh enp1s0f0
```

Скрипт выполняет следующие действия:
* отключает Hyper-Threading (`SMT`);
* фиксирует режим энергосбережения процессора `performance`;
* отключает коалесцирование прерываний (`rx-usecs 0`, `tx-usecs 0`), `EEE`, `GRO/LRO`;
* привязывает все прерывания сетевой карты (`IRQ`) исключительно к `CPU 0`.

*(Рекомендуется также физически извлечь внешние USB-накопители на время замеров и повысить приоритет потоков прерываний сетевой карты выше приоритета приложения)*:
```bash
for p in $(pgrep -f "irq/.*enp1s0f0"); do sudo chrt -f -p 90 "$p"; done
```

---

## 4. Рассылка файлов на узлы кластера

Для синхронного обновления кода или конфигураций на всех машинах используйте вспомогательные скрипты (предварительно указав IP-адреса узлов в массиве `HOSTS` / `$Hosts`):

* **Из Linux / macOS:**
  ```bash
  chmod +x send_files.sh
  ./send_files.sh node.hpp
  ./send_files.sh config.conf ~/og_cast/config.conf
  ```
* **Из Windows (PowerShell):**
  ```powershell
  .\send_files.ps1 node.hpp
  .\send_files.ps1 config.conf ~/og_cast/config.conf
  ```

---

## 5. Конфигурация (`config.conf`)

На каждом узле должен находиться файл `config.conf` со своим уникальным `node_id` (`0`, `1`, `2`, ...) и локальным IP-адресом интерфейса `iface_ip`:

```ini
# Параметры кластера и обмена
node_id         = 0
num_nodes       = 3
data_size       = 2048
cycles          = 1000000
duration_sec    = 0
mcast_ip        = 239.255.0.1
iface_ip        = 10.0.0.1
port            = 5000
timeout_us      = 50000
loopback        = false
out_file        = latencies.csv

# Параметры реального времени (PREEMPT_RT)
cpu             = 1
rt_priority     = 80
mlock_mem       = true
disable_cstates = true

# Параметры тестового краша (none | segfault | abort | divzero | sigkill | exception)
crash_mode      = none
crash_cycle     = -1
```

---

## 6. Запуск кластера

Запустите бинарный файл `mcast_node` с правами `sudo` на каждом из трёх узлов. Узлы автоматически синхронизируются на стартовом барьере `wait_for_peers()` и начнут обмен одновременно после подключения последнего участника.

### Вариант А: Запуск по конфигурации из файла (на заданное число циклов)

* **На узле 0 (`10.0.0.1`):**
  ```bash
  sudo ./mcast_node --config config.conf --id 0
  ```
* **На узле 1 (`10.0.0.2`):**
  ```bash
  sudo ./mcast_node --config config.conf --id 1
  ```
* **На узле 2 (`10.0.0.3`):**
  ```bash
  sudo ./mcast_node --config config.conf --id 2
  ```

### Вариант Б: Запуск на фиксированное время (`--duration`)

Чтобы запустить обмен на 10 секунд с переопределением размера пакета (например, `1400` байт):

```bash
sudo ./mcast_node --config config.conf --id 0 --duration 10 --size 1400
```

### Основные флаги командной строки (переопределяют `config.conf`)

| Флаг | Описание |
| :--- | :--- |
| `-c, --config <файл>` | Путь к конфигурационному файлу |
| `-i, --id <число>` | Уникальный идентификатор узла (`0 .. num_nodes - 1`) |
| `-n, --nodes <число>` | Общее количество узлов в группе (`2 .. 10`) |
| `-s, --size <байт>` | Размер передаваемого сообщения в байтах (`1 .. 102400`) |
| `-k, --cycles <число>` | Количество вычислительных циклов |
| `-d, --duration <сек>` | Длительность теста в секундах (включает режим по времени) |
| `--cpu <ядро>` | Номер ядра CPU для привязки процесса |
| `--rt-prio <1..99>` | Приоритет планировщика `SCHED_FIFO` (`0` — отключить) |
| `-o, --out <файл>` | Путь к выходному CSV-файлу с замерами задержек |
| `--crash <режим>` | Имитация сбоя (`segfault`, `abort`, `divzero`, `sigkill`, `exception`) |
| `--crash-cycle <N>` | Номер цикла для срабатывания краша (`-1` — сразу при старте) |

---

## 7. Проверка результатов и диагностика

### 7.1. Анализ задержек из `latencies.csv`

После завершения прогона программа выводит сводку в консоль (`p50`, `p95`, `p99`, `max`, `timeouts`, `chk`) и сохраняет время каждого такта в `latencies.csv`.

Найти 5 самых длительных циклов:
```bash
tail -n +2 latencies.csv | sort -t, -k2,2 -nr | head -n 5
```

### 7.2. Локальный стенд (без 3 машин)

Для проверки сборки и построения графиков на одном ПК через `loopback` используйте Python-скрипт:
```bash
python3 tests/bench.py
```

### 7.3. Проверка дампа памяти `./core` при краш-тесте

```bash
ulimit -c unlimited
sudo sysctl -w kernel.core_pattern=core
./mcast_node_debug --config config.conf --crash segfault
gdb -batch -ex "bt" -ex "frame 0" ./mcast_node_debug core
```