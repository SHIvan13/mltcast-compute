#!/usr/bin/env bash
set -euo pipefail

if [ "$EUID" -ne 0 ]; then
    echo "Запустите скрипт через sudo: sudo ./tune_rt.sh [имя_интерфейса]"
    exit 1
fi

if ! command -v ethtool >/dev/null 2>&1; then
    echo "Установите ethtool: sudo apt update && sudo apt install -y ethtool"
    exit 1
fi

IFACE="${1:-$(ip -o link show up | awk -F': ' '$2 ~ /^(en|eth)/ {print $2; exit}')}"
IRQ_CPU="0"

if [ -z "$IFACE" ]; then
    echo "Не найден активный Ethernet-интерфейс. Укажите вручную: sudo ./tune_rt.sh <iface>"
    ip -br link
    exit 1
fi

echo "=== Настройка low-latency для i3-2120 | $IFACE (IRQ -> CPU $IRQ_CPU, App -> CPU 1) ==="

# 1. Отключение Hyper-Threading (SMT) на лету, если не отключено через GRUB
if [ -w /sys/devices/system/cpu/smt/control ]; then
    echo off > /sys/devices/system/cpu/smt/control 2>/dev/null || true
fi

# 2. Отключение коалесцирования прерываний NIC
ethtool -C "$IFACE" adaptive-rx off adaptive-tx off rx-usecs 0 tx-usecs 0 2>/dev/null \
    || ethtool -C "$IFACE" rx-usecs 0 tx-usecs 0 2>/dev/null \
    || ethtool -C "$IFACE" rx-usecs 1 tx-usecs 1 2>/dev/null \
    || echo "[WARN] Драйвер $IFACE не поддерживает настройку coalescing"

# 3. Отключение EEE, GRO/LRO и пауз flow-control
ethtool --set-eee "$IFACE" eee off 2>/dev/null || true
ethtool -K "$IFACE" gro off lro off 2>/dev/null || true
ethtool -A "$IFACE" rx off tx off 2>/dev/null || true

# 4. Сетевые буферы, ядерный busy-poll и снятие лимита RT-троттлинга
sysctl -q -w net.core.rmem_max=16777216
sysctl -q -w net.core.wmem_max=16777216
sysctl -q -w net.core.rmem_default=4194304
sysctl -q -w net.core.wmem_default=4194304
sysctl -q -w net.core.busy_poll=50
sysctl -q -w net.core.busy_read=50
sysctl -q -w net.core.netdev_max_backlog=16384
sysctl -q -w kernel.sched_rt_runtime_us=-1

# 5. Фиксация максимальной частоты 3.30 ГГц на обоих физических ядрах
for f in /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor; do
    [ -w "$f" ] && echo performance > "$f"
done

# 6. Остановка irqbalance и привязка всех прерываний сетевой карты к CPU 0
systemctl stop irqbalance 2>/dev/null || true
IRQS=$(grep -E "${IFACE}($|[-_ ])" /proc/interrupts | awk -F: '{print $1}' | tr -d ' ' || true)
if [ -z "$IRQS" ]; then
    BUS=$(ethtool -i "$IFACE" 2>/dev/null | awk '/bus-info:/ {print $2}' || true)
    [ -n "$BUS" ] && IRQS=$(grep "$BUS" /proc/interrupts | awk -F: '{print $1}' | tr -d ' ' || true)
fi

if [ -n "$IRQS" ]; then
    for irq in $IRQS; do
        echo "$IRQ_CPU" > "/proc/irq/$irq/smp_affinity_list" 2>/dev/null || true
    done
    echo "IRQ сетевой карты ($IRQS) привязаны к CPU $IRQ_CPU"
fi

echo ""
echo "=== Проверка ==="
echo "Активные CPU: $(cat /sys/devices/system/cpu/online)"
echo "Частота CPU 1: $(awk '{printf "%.0f MHz\n", $1/1000}' /sys/devices/system/cpu/cpu1/cpufreq/scaling_cur_freq 2>/dev/null || echo n/a)"
ethtool -c "$IFACE" 2>/dev/null | grep -E "Adaptive|rx-usecs|tx-usecs" || true
echo "Готово. Запускайте ./node с флагом --cpu 1"
EOF
chmod +x tune_rt.sh