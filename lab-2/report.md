# Lab 2 報告 — Linux 核心驅動與 MSP430FR4133 FRAM 非揮發性溫度監控

**課程：** NVM Lab 2  
**日期：** 2026-12-28  
**Part 1 環境：** Debian 13（trixie，`x86_64`，QEMU/KVM）、原始核心 `6.12.113+deb13-amd64` → 重編核心 `6.12.123-memory-lab-2-part-1+`  
**Part 2 環境：** Fedora Linux 44（`x86_64`）、TI `MSP430-GCC-OPENSOURCE`（`msp430-elf-gcc`、`gdb_agent_console`、`msp430-elf-gdb`）、TI `MSP-EXP430FR4133 LaunchPad`  
**參考文件：** [Lab 2.pdf](../instructions/Lab%202.pdf)、[demo-instruction.md](../instructions/demo-instruction.md)

---

## 1. 實驗目標

本實驗分為兩大部分（各佔 50%），分別練習 Linux 核心模組開發／核心重編整合，以及非揮發性記憶體（FRAM）在嵌入式系統中的斷電資料保存與回復機制。交付項目如下：

- **Part 1 — Linux 核心驅動與重編核心（50%）：**
  1. 驗證系統核心標頭檔與編譯工具已安裝（5 pts）。
  2. 撰寫 Hello World 核心模組與 `Makefile` 並完成獨立編譯（10 pts）。
  3. 使用 `insmod` / `rmmod` 動態載入與卸載模組，並透過 `dmesg` 驗證（10 pts）。
  4. 下載 Linux 核心原始碼，將模組改以 built-in（`=y`）方式重編進核心並以 `dmesg` 驗證（15 pts）。
  5. 展示模組於開機時自動載入（或 `modprobe` 手動載入），並附截圖與流程報告（10 pts）。
- **Part 2 — MSP430FR4133 FRAM 溫度擷取與斷電回復（50%）：**
  1. 設定內部溫度感測器與 ADC，實作 `readTemperature()` 週期性讀取溫度（10 pts）。
  2. 建立 Data FRAM 儲存結構，每次量測後立即寫入 FRAM（10 pts）。
  3. 實作斷電回復機制，重開機後先讀回最後一筆有效溫度資料並延續使用（10 pts）。
  4. 以 FRAM 讀回之溫度進行過熱門檻判斷，超過門檻時點亮 LED 警示（10 pts）。
  5. 模擬實體斷電與上電回復，驗證溫度資料與警示狀態正確復原（10 pts）。

---

## 2. Part 1 — Linux 核心模組與重編核心（50%）

### 2.1 環境設定與套件驗證（5 pts）

| 項目 | 內容 |
|---|---|
| 平台／VM | QEMU/KVM（`x86_64`） |
| 作業系統 | Debian 13（trixie） |
| 原始核心版本 | `6.12.113+deb13-amd64` |
| 重編後核心版本 | `6.12.123-memory-lab-2-part-1+`（`#17 SMP PREEMPT_DYNAMIC`，`bindeb-pkg` 套件版號 `6.12.123-00001-gbbdd556eef39-17`） |
| 編譯套件 | `build-essential`（`12.12`）、`linux-headers-$(uname -r)`、`kmod` |

驗證與安裝指令：

```bash
uname -r
sudo apt update && sudo apt install build-essential linux-headers-$(uname -r) kmod
```

實測確認 `build-essential`（`12.12`）與 `linux-headers-6.12.123-memory-lab-2-part-1+`（`6.12.123-00001-gbbdd556eef39-17`）皆已安裝且為最新版本：

![環境設定與套件驗證](part-1/results/p1-1-env.png)

### 2.2 Hello World 獨立核心模組與 Makefile（10 pts）

核心模組實作於 `hello_world.c`（與 [`part-1/linux.patch`](part-1/linux.patch) 中的原始碼一致）：

```c
// SPDX-License-Identifier: GPL-2.0
#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("SquidSpirit");
MODULE_DESCRIPTION("A simple Hello World module");

static int __init hello_init(void)
{
	printk(KERN_INFO "Hello, world!\n");
	return 0;
}

static void __exit hello_exit(void)
{
	printk(KERN_INFO "Goodbye, world!\n");
}

module_init(hello_init);
module_exit(hello_exit);
```

- `hello_init()` 以 `__init` 標記，於模組載入（或 built-in 核心開機初始化）時透過 `printk(KERN_INFO ...)` 輸出 `Hello, world!`。
- `hello_exit()` 以 `__exit` 標記，於動態卸載時輸出 `Goodbye, world!`。

Out-of-tree 編譯用 `Makefile`：

```makefile
obj-m += hello_world.o

all:
	make -C /lib/modules/$(shell uname -r)/build M=$(PWD) modules

clean:
	make -C /lib/modules/$(shell uname -r)/build M=$(PWD) clean
```

實測於 `~/hello-mod` 對照 `/usr/src/linux-headers-6.12.113+deb13-amd64` 完成編譯，成功產生 `hello_world.ko`（`172,928` bytes）與 `hello_world.o`（`16,008` bytes）：

![Hello World 獨立核心模組編譯與產出](part-1/results/p1-2-build-ko.png)

### 2.3 動態載入、卸載與 `dmesg` 驗證（10 pts）

編譯完成後，以 `insmod` 動態載入並以 `rmmod` 卸載模組，確認核心日誌輸出：

```bash
sudo insmod hello_world.ko
lsmod | grep hello_world
sudo rmmod hello_world
sudo dmesg | tail -n 10
```

預期於 `dmesg` 看到以下兩筆訊息：

- 載入時：`Hello, world!`
- 卸載時：`Goodbye, world!`

實測 `lsmod | grep hello_world` 顯示 `hello_world  12288  0`；`sudo dmesg | tail -n 10` 可見載入時輸出 `[   28.737817] Hello, world!`、卸載時輸出 `[   43.048184] Goodbye, world!`：

![動態載入、卸載與 dmesg 驗證](part-1/results/p1-3-insmod-rmmod.png)

### 2.4 重編核心以 Built-in 方式整合模組（15 pts）

本實驗將核心原始碼的修改整理於 [`part-1/linux.patch`](part-1/linux.patch)（共 3 個檔案、30 行新增）：

| 核心樹檔案 | 變更摘要 |
|---|---|
| `drivers/misc/Kconfig` | 新增 `HELLO_WORLD` 設定項（`tristate`、`default y`）與說明文字 |
| `drivers/misc/Makefile` | 新增 `obj-$(CONFIG_HELLO_WORLD) += hello_world.o` |
| `drivers/misc/hello_world.c` | 新增 Hello World 核心模組原始碼（22 行） |

將 `CONFIG_HELLO_WORLD` 設為 `default y` 後，Kbuild 會將 `hello_world.o` 直接連結進核心映像檔 `vmlinux`（built-in），而非編譯為獨立的 `.ko` 檔案。

重編與安裝主要流程：

1. 下載 Linux `6.12.123` 核心原始碼並套用 [`part-1/linux.patch`](part-1/linux.patch)（產生套件版本 `6.12.123-00001-gbbdd556eef39-17`）。
2. 沿用既有核心設定並確認 `CONFIG_HELLO_WORLD=y`（`make olddefconfig` 或 `make menuconfig`）。
3. 透過 `make -j$(nproc) bindeb-pkg` 編譯打包，並以 `sudo dpkg -i` 一併安裝 `linux-image` 與 `linux-headers` 套件。
4. 重新開機切換至新核心。

重開機後執行下列指令驗證 built-in 狀態：

```bash
uname -a
grep CONFIG_HELLO_WORLD /boot/config-$(uname -r)
grep hello_world /lib/modules/$(uname -r)/modules.builtin
modinfo hello_world
lsmod | grep hello_world
sudo dmesg -xT | grep -i "Hello, world"
```

| 驗證項目 | 實測結果 |
|---|---|
| `uname -a` | `Linux debian 6.12.123-memory-lab-2-part-1+ #17 SMP PREEMPT_DYNAMIC Thu Dec 24 09:03:41 CST 2026 x86_64 GNU/Linux` |
| `grep CONFIG_HELLO_WORLD /boot/config-$(uname -r)` | `CONFIG_HELLO_WORLD=y` |
| `grep hello_world .../modules.builtin` | `kernel/drivers/misc/hello_world.ko` |
| `sudo modinfo hello_world` | `name: hello_world`、`filename: (builtin)`、`author: SquidSpirit`、`license: GPL`、`file: drivers/misc/hello_world` |
| `lsmod \| grep hello_world` | 無輸出（結束碼 `1`，非動態載入模組） |
| `sudo dmesg -xT \| grep -i "Hello, world"` | `kern  :info  : [Mon Dec 28 03:31:59 2026] Hello, world!` |

![重編核心 Built-in 模組驗證](part-1/results/p1-4-builtin-verify.png)

### 2.5 開機自動載入展示（10 pts）

因 `hello_world` 以 built-in（`CONFIG_HELLO_WORLD=y`）編入核心，開機時核心初始化流程（`do_initcalls()`）會自動執行 `module_init(hello_init)`，不需要手動執行 `insmod` 或 `modprobe`。現場 demo 與報告皆可透過第 2.4 節的 `uname -a`、`modinfo hello_world`、`modules.builtin` 與 `sudo dmesg -xT | grep -i "Hello, world"` 直接證明模組於每次開機自動執行。

*(註：因 built-in 模組無法卸載，`__exit` 區段的 `hello_exit()` 不會被執行，因此 `dmesg` 不會出現 `Goodbye, world!`，此為預期行為。)*

---

## 3. Part 2 — MSP430FR4133 FRAM 溫度擷取與斷電回復（50%）

### 3.1 硬體平台、工具鏈與模組架構

本部分使用 **TI MSP-EXP430FR4133 LaunchPad**，並在 Linux（Fedora 44 `x86_64`）上採用 **TI 官方 `MSP430-GCC-OPENSOURCE`**（`msp430-elf-gcc` + `msp430-elf-size` + 內建 `gdb_agent_console` / `msp430-elf-gdb`，搭配 `ncurses-compat-libs`）進行編譯、燒錄與 FRAM 記憶體檢視。

- eZ-FET USB 裝置 ID（實測）：`2047:0013`（`if00` 為 `MSP Debug Interface`；`if02` 為 `MSP Application UART`，9600 8N1）。
- 完整環境安裝與 udev 設定詳見 [`part-2/README.md`](part-2/README.md)。

#### 硬體腳位與記憶體配置

| 腳位／區段 | 用途 | 備註 |
|---|---|---|
| `P4.0` | **LED2（綠燈）— 過熱警示** | `P1.0` 與 Backchannel UART `UCA0TXD` 共用，故改用獨立無衝突的 `P4.0` |
| `P1.0` / `P1.1` | `eUSCI_A0` UART（TXD / RXD） | 經 eZ-FET 轉 USB 虛擬串列埠（Linux `/dev/ttyACM*`，9600 8N1） |
| `P1.2` | 按鍵 **S1**（active low） | 短按切換 LCD 畫面；長按約 `0.8 s` 切換 `°C` / `°F`（寫入 FRAM） |
| `P2.6` | 按鍵 **S2**（active low） | 短按循環調整過熱門檻（`28.0 °C`–`12.0 °C`，步進 `-2.0 °C`）；長按約 `2.0 s` 清除 FRAM |
| `L0–L26`, `L36–L39` | 板載 `LCD_E`（FH-1138P） | 6 字元 4-mux 段碼顯示，使用內部 32768 Hz ACLK（REFO）與 `VLCD_6`（約 2.96 V） |
| `0x1800–0x19FF` | Data FRAM（`INFOMEM` / `.infoA`） | 512 bytes（`NOLOAD`），放置 A/B 雙緩衝紀錄與 8 筆歷史環形緩衝區 |

#### 軟體模組分類

| 模組／檔案 | 分類 | 職責 |
|---|---|---|
| [`part-2/src/temp_sensor.h`](part-2/src/temp_sensor.h) / [`part-2/src/temp_sensor.c`](part-2/src/temp_sensor.c) | 核心 Lab | 內部溫度感測器初始化、10-bit ADC 讀取、4 次平均濾波、TLV 兩點校準換算 |
| [`part-2/src/fram_store.h`](part-2/src/fram_store.h) / [`part-2/src/fram_store.c`](part-2/src/fram_store.c) | 核心 Lab | Data FRAM v3 雙緩衝 A/B 寫入、checksum 驗證、`commit_gen` 世代選擇、8 筆歷史緩衝區 |
| [`part-2/src/main.c`](part-2/src/main.c) | 核心 Lab | 開機 FRAM 回復流程、`processTemperatureFromFRAM()`、週期採樣、按鍵與 UART 指令整合 |
| [`part-2/src/board.h`](part-2/src/board.h) / [`part-2/src/board.c`](part-2/src/board.c) | 週邊驅動 | LED2／S1／S2 GPIO、解除 `LOCKLPM5`、Timer0_A 毫秒延遲、軟體 BOR |
| [`part-2/src/uart.h`](part-2/src/uart.h) / [`part-2/src/uart.c`](part-2/src/uart.c) | 週邊驅動 | `eUSCI_A0` UART 初始化、格式化輸出（字串、整數、16-bit hex、溫度單位）與非阻塞接收 |
| [`part-2/src/lcd.h`](part-2/src/lcd.h) / [`part-2/src/lcd.c`](part-2/src/lcd.c) | 週邊驅動 | `LCD_E` 段碼顯示驅動（無全域應用狀態，由參數控制單位、`REC` 與 `!` 圖示） |
| [`part-2/Makefile`](part-2/Makefile) | 建置工具 | `msp430-elf-gcc` 編譯、`gdb_agent_console` + `msp430-elf-gdb` 燒錄與讀取 FRAM、`monitor` 啟動 |
| [`part-2/scripts/monitor.py`](part-2/scripts/monitor.py) | 監控工具 | 僅用標準函式庫之自動重連 UART 監控腳本，Linux 透過 sysfs 自動辨識 `MSP Application UART` |

### 3.2 內部溫度感測器與 ADC 設定（10 pts）

實作於 [`part-2/src/temp_sensor.c`](part-2/src/temp_sensor.c)，保留作業要求之函式名稱 `initTemperatureSensor()` 與 `readTemperature()`。

[Lab 2.pdf](../instructions/Lab%202.pdf) 提供的骨架程式使用 `ADC12` 暫存器（`ADC12CTL0`、`ADC12INCH_10`），但 **MSP430FR4133 實際搭載的是 10-bit `ADC` 模組**，因此本實作改為對應的硬體設定：

| 設定項目 | 講義 `ADC12` 骨架 | MSP430FR4133 實際設定 |
|---|---|---|
| 參考電壓與感測器電源 | 未開啟 | `PMMCTL0_H = PMMPW_H; PMMCTL2 \|= INTREFEN \| TSENSOREN; PMMCTL0_H = 0x00;`（等待穩定 `boardDelayMs(2U)`） |
| ADC 控制與採樣時間 | `ADC12SHT0_2 \| ADC12ON` | `ADCSHT_8 \| ADCON`（256 ADC clock 週期，滿足感測器建立時間需求） |
| 解析度與觸發模式 | `ADC12SHP` | `ADCCTL1 = ADCSHP`、`ADCCTL2 = ADCRES_1`（10-bit：`0..1023`） |
| 輸入通道與參考電壓 | `ADC12INCH_10` | `ADCMCTL0 = ADCSREF_1 \| ADCINCH_12`（1.5 V 內部參考電壓、通道 A12） |
| 啟動轉換與讀值 | `ADC12SC` / `ADC12IFG` / `ADC12MEM0` | `ADCSC` / `ADCIFG0` / `ADCMEM0` |

為降低單次量測雜訊，`readTemperatureFiltered()` 會連續讀取 4 次並取四捨五入平均（`(sum + 2) >> 2`）。接著 `rawToCelsiusX10()` 讀取晶片出廠 TLV 兩點校準常數（`0x1A1A` 為 30 °C、`0x1A1C` 為 85 °C；若 TLV 無效則退回 fallback 值 `493` / `588`），以線性內插換算為 `0.1 °C` 單位：

$$T_{0.1^\circ\text{C}} = 300 + \mathrm{round}\!\left(\frac{(\text{raw} - \text{Cal}_{30}) \times 550}{\text{Cal}_{85} - \text{Cal}_{30}}\right)$$

### 3.3 Data FRAM 即時儲存設計（10 pts）

實作於 [`part-2/src/fram_store.h`](part-2/src/fram_store.h) 與 [`part-2/src/fram_store.c`](part-2/src/fram_store.c)。持久化結構 `FramStorage` 以 `__attribute__((section(".infoA"), used))` 配置於 Data FRAM（`INFOMEM` @ `0x1800–0x19FF`，linker script 中標記為 `NOLOAD`），確保重置、斷電與重新燒錄程式碼時都不會覆蓋既有的溫度資料。

- **寫入保護控制：** 每次寫入前設定 `SYSCFG0 = FWPW | PFWP` 僅解鎖 Data FRAM（維持 Program FRAM 寫入保護）；寫入完畢立即以 `SYSCFG0 = FWPW | PFWP | DFWP` 重新上鎖。
- **Record Schema v3 欄位：**

| 欄位 | 型別 | 說明 |
|---|---|---|
| `magic` | `uint16_t` | 有效標記 `0x5445`（`"TE"`），最後寫入以達成原子提交 |
| `version` | `uint16_t` | Schema 版本 `0x0003` |
| `seq` | `uint32_t` | 單調遞增之溫度採樣序號 |
| `commit_gen` | `uint32_t` | 單調遞增之 FRAM 提交世代計數（區分同 `seq` 的設定更新） |
| `raw_adc` | `uint16_t` | 原始 10-bit ADC 讀值 |
| `temp_c_x10` | `int16_t` | 換算後攝氏溫度（`0.1 °C` 單位） |
| `threshold_c_x10` | `int16_t` | 過熱判斷門檻（預設 `240` = `24.0 °C`，範圍 `12.0–28.0 °C`） |
| `boot_count` | `uint16_t` | 累計開機次數 |
| `overheat` | `uint16_t` | 過熱旗標（`temp_c_x10 >= threshold_c_x10` 時為 `1`） |
| `unit_f` | `uint16_t` | 顯示單位偏好（`0` = °C，`1` = °F） |
| `checksum` | `uint16_t` | 涵蓋前述欄位的 16-bit 完整性校驗碼 |

- **原子 A/B 雙緩衝（ping-pong）提交流程：** 每次寫入（`writeRecordToFRAM()`）皆針對非作用中的另一個 slot 進行三步驟更新：
  1. 先將目標 slot 的 `magic` 設為 `0x0000`（標記寫入中／無效）。
  2. 寫入所有 payload 欄位（`version`、`seq`、`commit_gen`、`raw_adc`、`temp_c_x10`、`threshold_c_x10`、`boot_count`、`overheat`、`unit_f`）。
  3. 最後才寫入 `checksum` 與 `magic = 0x5445` 正式提交。

  若寫入途中突然斷電，目標 slot 因缺少有效 magic／checksum 會被忽略，另一個完整舊 slot 仍可安全復原。每次新採樣（`framSaveSample()`）亦會同步寫入最近 8 筆環形歷史緩衝區（`FRAM_HISTORY_LEN = 8`）。

### 3.4 斷電回復機制（10 pts）

開機後在 [`part-2/src/main.c`](part-2/src/main.c) 的 `main()` 中，**於進行任何新的 ADC 採樣之前**，會先執行回復流程：

1. 呼叫 `framRecover()` 同時讀取 Slot A 與 Slot B，檢查 `magic`、`version` 與 `checksum`。
2. 若兩者皆有效，選出 **`commit_gen` 較大**的 slot（確保即便在同一個 `seq` 下僅變更門檻或 °C/°F 單位後立即斷電，重開機仍能選到最新設定）。
3. 還原 `seq`、`threshold_c_x10`、`unit_f` 與最後一筆溫度紀錄，並將 `boot_count` 加 1。
4. 立即呼叫 `processTemperatureFromFRAM()` 套用 LED2 過熱狀態，並於 LCD 顯示 `R XX.X°C`（或 `°F`）同時點亮 `REC` 圖示。
5. 呼叫 `framUpdateRecord()` 寫回遞增後的 `boot_count`（不覆蓋最後一筆溫度讀值與歷史緩衝區）。
6. 透過 UART 輸出 `[RECOVERY]` 訊息並維持約 3 秒 `[RECOVERY-HOLD]` 提示，方便 USB 拔插重連後的監控程式與現場展示觀察復原結果；之後才進入每秒一次的週期採樣迴圈。

若兩個 slot 皆無有效資料（初次燒錄或清除 FRAM 後），則初始化 `boot_count = 1`、`seq = 0`、門檻 `24.0 °C` 並將歷史緩衝區計數歸零。

### 3.5 溫度資料應用與過熱警示（10 pts）

在 [`part-2/src/main.c`](part-2/src/main.c) 的 `processTemperatureFromFRAM()` 中，每次新溫度寫入 FRAM 後都會**重新從 FRAM 讀回最新有效紀錄**，再與門檻比較：

- 若 `rec.temp_c_x10 >= rec.threshold_c_x10`：點亮板載 **LED2（綠燈，`P4.0`）** 並在 LCD 點亮 **`!`** 驚嘆號圖示（`OVERHEAT`）。
- 若低於門檻：熄滅 LED2 與 `!` 圖示（`NORMAL`）。

使用 `P4.0`（LED2）的原因是 MSP-EXP430FR4133 上 **`P1.0` 同時連接 LED1 與 Backchannel UART 的 `UCA0TXD`**；改用 LED2 可避免燈號與 UART 輸出互相衝突。

此外，為方便單機與現場 demo 調整門檻，系統同時支援：

- **UART 互動指令**（透過 `make monitor`）：`+` / `-`（門檻 ±1.0 °C）、`m`（切換 LCD 模式）、`u`（切換 °C / °F）、`r`（印出 FRAM A/B slot 與歷史 dump）、`c`（清除 FRAM）、`b`（軟體 BOR 重啟）。
- **實體按鍵**：S1 短按切換 LCD 畫面（當下溫度／上次 FRAM 復原溫度／門檻）、長按切換 °C / °F；S2 短按循環調整門檻（`28.0 °C`–`12.0 °C`，步進 `-2.0 °C`）、長按清除 FRAM。

### 3.6 斷電與回復實機測試驗證（10 pts）

建置與燒錄指令：

```bash
cd lab-2/part-2
make
make flash
```

實測 `msp430-elf-size` 輸出 `text = 6698`、`data = 104`、`bss = 216`、`dec = 7018`（`0x1b6a`）；GDB `load` 共寫入 `6,802` bytes（`.rodata` @ `0xc400`、`.rodata2` @ `0xc91a`、`.text` @ `0xc97c`、`.data` @ `0xde8a`、`__reset_vector` @ `0xfffe`，`Start address 0x0000c97c`），且未覆寫 `.infoA`（`0x1800`）：

![MSP430FR4133 編譯與燒錄輸出](part-2/results/p2-1-build-flash.png)

斷電回復測試步驟：

1. 執行 `make monitor`（自動偵測 Linux `MSP Application UART` `/dev/ttyACM*`，9600 8N1），觀察開機與 `[SAMPLE]` 溫度輸出。
2. 透過 S2 短按或 UART `-` 將過熱門檻調至接近或低於室溫（亦可用手指按壓晶片升溫），確認 **LED2 綠燈**與 LCD **`!`** 圖示亮起。
3. **直接拔掉 USB 線**讓開發板完全斷電，等待數秒。
4. **重新插上 USB 線**，確認：
   - LCD 立即顯示 `R XX.X°C`（或 `°F`）並亮起 `REC` 與 `!`（若超過門檻）約 3 秒。
   - `make monitor` 自動重連並印出 `[RECOVERY]` 與 `[RECOVERY-HOLD 1/3..3/3]`，驗證 `temp`、`seq`、`thr`、`unit`、`LED2` 皆與斷電前一致，且 `boot` 次數 +1、`seq` 接續累加。
5. 關閉 `make monitor` 後執行 `make dump-fram`（或於 monitor 中輸入 `r`），直接檢查 `0x1800` 起的原始 FRAM 內容（小端序開頭 `45 54 03 00` 代表 `magic = 0x5445`、`version = 0x0003`）。

**UART 斷電回復實測：** 連接 `/dev/ttyACM2 @ 9600 8N1`，門檻設為 `14.0 °C`；`boot=#1` 期間 `seq=#89`（`14.1 °C`）與 `seq=#91`（`15.4 °C`）觸發 `OVERHEAT (LED2=ON)`，斷電前最後一筆為 `seq=#92`（`slot=B`、`raw=643`、`temp=13.7 °C`、`NORMAL (LED2=OFF)`）。拔除 USB 顯示 `Disconnected` 後重插電，`[RECOVERY-HOLD 1/3..3/3]` 立即從 FRAM 復原 `temp=13.7 C (seq=#92, thr=14.0 C, LED2=OFF)`，隨後於 `boot=#2` 接續累加 `seq=#93..#100`（`seq=#100` 達 `14.1 °C` 再次觸發 `OVERHEAT (LED2=ON)`）：

![UART 斷電回復實測輸出](part-2/results/p2-2-uart-recovery.png)

**JTAG 原始 FRAM 內容檢視（`0x1800–0x187F`）：**

- **Slot A（`0x1800–0x1819`，最新有效紀錄）：** `magic = 0x5445`（`45 54`）、`version = 0x0003`（`03 00`）、`seq = #138`（`0x8a`）、`commit_gen = 144`（`0x90`）、`raw_adc = 645`（`0x0285`）、`temp_c_x10 = 145`（`14.5 °C`、`0x0091`）、`threshold_c_x10 = 140`（`14.0 °C`、`0x008c`）、`boot_count = 2`、`overheat = 1`、`unit_f = 0`（°C）、`checksum = 0xe5d5`。
- **Slot B（`0x181A–0x1833`）：** `magic = 0x5445`、`version = 0x0003`、`seq = #137`（`0x89`）、`commit_gen = 143`（`0x8f`）、`checksum = 0xe248`。
- **歷史緩衝區標頭（`0x1834–0x1837`）：** `history_head = 2`、`history_count = 8`（已存滿 8 筆環形紀錄）。

![JTAG 讀取 Data FRAM 0x1800 內容](part-2/results/p2-3-fram-dump.png)

**實機展示動畫（`480×640` 3:4、8 fps、無音訊）：** 呈現 MSP-EXP430FR4133 LaunchPad 執行期間 LCD 顯示溫度（`14.1°C`）、`!` 過熱警示圖示與綠燈 **LED2（`P4.0`）** 點亮狀態：

![MSP-EXP430FR4133 過熱警示與斷電回復實機動畫](part-2/results/p2-4-board-overheat.webp)

---

## 4. 討論與設計考量

### 4.1 Part 1：Loadable Module（`=m`）與 Built-in（`=y`）的差異

- 獨立模組（`=m`）產生 `.ko` 檔，可於執行期以 `insmod`/`modprobe` 載入並以 `rmmod` 卸載，因此 `hello_init()` 與 `hello_exit()` 皆會觸發，且可在 `lsmod` 中看到。
- Built-in（`=y`）直接連結進核心映像檔 `vmlinux`，開機時由核心自動呼叫 `__init` 函式（執行後釋放該段記憶體），且因無法卸載而略過 `__exit` 區段；故 `lsmod` 不會顯示，改以 `/boot/config-$(uname -r)`、`modules.builtin`、`modinfo` 與 `dmesg` 驗證。

### 4.2 Part 2：`ADC12` 講義骨架與 MSP430FR4133 硬體差異

講義範例沿用較常見的 `ADC12` 系列暫存器與通道 `ADC12INCH_10`，但 MSP430FR4133 內建的是 10-bit `ADC` 且溫度感測器位於通道 `A12`（`ADCINCH_12`）。同時必須透過 `PMMCTL2` 啟用 `INTREFEN` 與 `TSENSOREN` 並搭配足夠的 sample-and-hold 時間（`ADCSHT_8`），否則讀值將停留在雜訊或無法反映溫度變化。加上出廠 TLV 兩點校準後，才能將原始 ADC 碼換算為具物理意義的攝氏／華氏溫度。

### 4.3 Part 2：為何採用 Data FRAM `.infoA` + A/B 雙緩衝 + `commit_gen`

- MSP430FR4133 的 SRAM 在斷電後會立即遺失；Program FRAM 則與程式碼共用且應保持寫入保護，避免誤寫毀損韌體。將資料集中放在獨立的 Data FRAM（`.infoA`、`NOLOAD`）並以 `SYSCFG0` 動態解鎖／上鎖，兼顧持久性與安全性。
- 單一結構體若在寫入一半時斷電，會留下半新半舊的損毀紀錄。A/B ping-pong 加上 checksum 與最後寫入 `magic` 可確保永遠至少有一份完整有效紀錄。
- 引入 `commit_gen` 而非僅比較 `seq`，可解決同一次採樣週期內修改門檻或 °C/°F 單位（`seq` 不變但寫入另一 slot）時，重開機誤選舊 slot 的邊界問題。

### 4.4 Part 2：LED 腳位選擇（`P4.0` vs `P1.0`）

MSP-EXP430FR4133 LaunchPad 上 `P1.0` 同時接至 LED1 與 eZ-FET Backchannel UART `UCA0TXD`。若同時使用 LED1 與 UART，TX 訊號會干擾燈號且無法獨立控制過熱警示。改用獨立的 `P4.0`（LED2 綠燈）即可同時保有清楚的過熱燈號與完整的 UART 診斷輸出。

---

## 5. 交付項目與評分對照

| 部分 | 配分 | 評分項目 | 對應章節與程式 | 狀態／證據 |
|---|---:|---|---|---|
| Part 1 | 5 pts | 環境設定與 kernel headers 驗證 | 第 2.1 節 | [`p1-1-env.png`](part-1/results/p1-1-env.png) |
| Part 1 | 10 pts | Hello World 模組與 `Makefile` | 第 2.2 節 | [`p1-2-build-ko.png`](part-1/results/p1-2-build-ko.png) |
| Part 1 | 10 pts | `insmod` / `rmmod` 與 `dmesg` 驗證 | 第 2.3 節 | [`p1-3-insmod-rmmod.png`](part-1/results/p1-3-insmod-rmmod.png) |
| Part 1 | 15 pts | 重編核心並以 built-in 整合模組 | 第 2.4 節、[`part-1/linux.patch`](part-1/linux.patch) | [`p1-4-builtin-verify.png`](part-1/results/p1-4-builtin-verify.png) |
| Part 1 | 10 pts | 開機自動載入展示（Live Demo） | 第 2.5 節、[demo-instruction.md](../instructions/demo-instruction.md) | 現場展示 `dmesg` / `modinfo` / `modules.builtin`（[`p1-4-builtin-verify.png`](part-1/results/p1-4-builtin-verify.png)） |
| Part 2 | 10 pts | 設定溫度感測器與 `readTemperature()` | 第 3.2 節、[`part-2/src/temp_sensor.c`](part-2/src/temp_sensor.c) | 程式碼已完成，實測輸出見 [`p2-2-uart-recovery.png`](part-2/results/p2-2-uart-recovery.png) |
| Part 2 | 10 pts | FRAM 即時儲存 | 第 3.3 節、[`part-2/src/fram_store.c`](part-2/src/fram_store.c) | [`p2-3-fram-dump.png`](part-2/results/p2-3-fram-dump.png) |
| Part 2 | 10 pts | 斷電回復機制 | 第 3.4 節、[`part-2/src/main.c`](part-2/src/main.c) | [`p2-2-uart-recovery.png`](part-2/results/p2-2-uart-recovery.png) |
| Part 2 | 10 pts | 溫度應用與 LED 過熱警示 | 第 3.5 節、[`part-2/src/main.c`](part-2/src/main.c)、[`part-2/src/board.c`](part-2/src/board.c) | [`p2-4-board-overheat.webp`](part-2/results/p2-4-board-overheat.webp) |
| Part 2 | 10 pts | 斷電回復模擬展示（Live Demo） | 第 3.6 節、[demo-instruction.md](../instructions/demo-instruction.md) | [`p2-1-build-flash.png`](part-2/results/p2-1-build-flash.png)、[`p2-2-uart-recovery.png`](part-2/results/p2-2-uart-recovery.png)、[`p2-3-fram-dump.png`](part-2/results/p2-3-fram-dump.png)、[`p2-4-board-overheat.webp`](part-2/results/p2-4-board-overheat.webp) + 現場拔插電 demo |

---

## 6. 附錄 — 主要命令與 Demo 速查

### Part 1（Linux 核心模組與 built-in 驗證）

```bash
# 1. 環境確認
uname -r
sudo apt update && sudo apt install build-essential linux-headers-$(uname -r) kmod

# 2. Out-of-tree 模組編譯與測試
make && ls -la
sudo insmod hello_world.ko
lsmod | grep hello_world
sudo rmmod hello_world
sudo dmesg | grep -E "Hello, world|Goodbye, world"

# 3. 重編核心開機後 built-in 驗證
uname -a
grep CONFIG_HELLO_WORLD /boot/config-$(uname -r)
grep hello_world /lib/modules/$(uname -r)/modules.builtin
sudo modinfo hello_world
lsmod | grep hello_world
sudo dmesg -xT | grep -i "Hello, world"
```

### Part 2（MSP430FR4133 建置、燒錄與斷電回復測試）

```bash
cd lab-2/part-2
make            # 編譯並連結產生 build/temp_fram.elf
make flash      # 透過 gdb_agent_console + msp430-elf-gdb 燒錄
make monitor    # 啟動自動重連 UART 監控 (9600 8N1)
make dump-fram  # 關閉 monitor 後透過 JTAG 讀取 0x1800 起 128 bytes
```

`make monitor` 常用單字元指令：`+` / `-`（門檻 ±1 °C）、`m`（LCD 模式）、`u`（°C / °F）、`r`（FRAM dump）、`c`（清除 FRAM）、`b`（軟體 BOR）。  
開發板按鍵：**S1** 短按切畫面／長按切 °C/°F；**S2** 短按調門檻／長按清 FRAM。
