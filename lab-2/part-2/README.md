# Lab 2 Part 2 — MSP430FR4133 FRAM 溫度擷取與斷電回復

本專案對應 [Lab 2.pdf](../../instructions/Lab%202.pdf) 第 2 頁的 **Part 2: Collecting and Processing Temperature Data on MSP430 FR4133 using FRAM (50%)**。

已從原本 macOS Apple Silicon 的 Clang/LLD 裸機繞道方案，重構為適用於 Linux（Fedora `x86_64`）的 **TI 官方 `MSP430-GCC-OPENSOURCE`**（`msp430-elf-gcc` + 內建 `gdb_agent_console` / `msp430-elf-gdb`）工具鏈，並將原本單檔 `src/main.c` 拆分為職責清楚的 C 模組（保留完整功能與 FRAM v3 雙緩衝結構）。

---

## 1. Linux（Fedora `x86_64`）工具鏈安裝與設定

1. **安裝 TI `MSP430-GCC-OPENSOURCE`（完整 Linux 64-bit 安裝包）**
   - 下載頁：<https://www.ti.com/tool/MSP430-GCC-OPENSOURCE>
   - 下載 `msp430-gcc-full-linux-x64-installer-*.run`（內含 `msp430-elf-gcc`、`include/` 官方支援檔、標準 `crt0`/`libgcc`/`newlib` 與預編譯 64-bit `libmsp430.so`）。
   - 建議安裝至 `/opt/ti/msp430-gcc` 或 `~/ti/msp430-gcc`（`Makefile` 會自動偵測，亦可透過 `make MSP430_GCC_DIR=/path/to/msp430-gcc` 覆寫）：
     ```bash
     chmod +x msp430-gcc-full-linux-x64-installer-*.run
     sudo ./msp430-gcc-full-linux-x64-installer-*.run
     ```
2. **安裝 `msp430-elf-gdb` 相容函式庫**（`msp430-elf-gdb` 依賴 `libncursesw.so.5` 與 `libtinfo.so.5`）
   ```bash
   sudo dnf install ncurses-compat-libs
   ```
3. **設定串列埠與 USB 權限**
   - Backchannel UART（`/dev/ttyACM*`）：
     ```bash
     sudo usermod -aG dialout $USER
     ```
     （重新登入後生效）
   - 本機實測 **MSP-EXP430FR4133 LaunchPad（eZ-FET）** USB ID 為 `2047:0013`：
     - `if00`：`MSP Debug Interface`
     - `if02`：`MSP Application UART`（9600 baud, 8N1）
   - 若非 root 執行 `gdb_agent_console`（`make flash` / `make dump-fram`）出現權限錯誤，新增 `/etc/udev/rules.d/71-ti-ezfet.rules`：
     ```udev
     SUBSYSTEM=="usb", ATTRS{idVendor}=="2047", ATTRS{idProduct}=="0013", MODE="0660", GROUP="dialout"
     ```
     再執行：
     ```bash
     sudo udevadm control --reload-rules && sudo udevadm trigger
     ```

---

## 2. 專案結構與模組分類

已移除 macOS 時期的 `src/startup.S`、`src/msp430fr4133_lld.ld`、`support/`（6 個 vendored TI 檔）以及手寫的 `memcpy` / 32-bit 乘除 helper，改用 TI `msp430-elf-gcc` 原生 runtime 與支援檔。

### A. 核心 Lab 邏輯模組（撰寫報告與檢視作業重點）

| 檔案 | 對應評分項目 | 實作重點 |
| :--- | :--- | :--- |
| [`src/temp_sensor.h`](src/temp_sensor.h)<br>[`src/temp_sensor.c`](src/temp_sensor.c) | **1. 內部溫度感測器設定與讀取 (10 pts)** | 保留題目函式名 `initTemperatureSensor()`、`readTemperature()`。MSP430FR4133 實際為 **10-bit ADC**：開啟內部 1.5V 參考電壓與溫度感測器（`PMMCTL2 \|= INTREFEN \| TSENSOREN`）、使用通道 `ADCINCH_12` 與 `ADCSHT_8`、4 次平均濾波，並以出廠 TLV 校準值（`0x1A1A` 30°C / `0x1A1C` 85°C）換算為 `0.1 °C` 與 `°F`。 |
| [`src/fram_store.h`](src/fram_store.h)<br>[`src/fram_store.c`](src/fram_store.c) | **2. FRAM 即時儲存 (10 pts)**<br>**3. 斷電回復機制 (10 pts)** | 將 `FramStorage` 置於 Data FRAM（`INFOMEM` / `.infoA` @ `0x1800–0x19FF`）。保留完整 schema v3：**A/B 雙緩衝（ping-pong）+ `commit_gen` 單調遞增世代計數 + 16-bit Checksum + 最後寫入 Magic `0x5445`**、持久化 `unit_f`（°C / °F）與最近 8 筆歷史環形緩衝區（`FRAM_HISTORY_LEN = 8`）。寫入前後以 `SYSCFG0` 僅解鎖並重新鎖定 Data FRAM。 |
| [`src/main.c`](src/main.c) | **3. 斷電回復流程 (10 pts)**<br>**4. 溫度資料應用 (10 pts)**<br>**5. 展示與互動流程 (10 pts)** | 開機後先呼叫 `framRecover()`（在進行任何新 ADC 量測前），復原溫度／閾值／單位／`boot_count` 並立即驅動 LED2 與 LCD 保留畫面約 3 秒；週期迴圈執行量測 → `framSaveSample()` → `processTemperatureFromFRAM()`（從 FRAM 讀回比對閾值並控制 LED2）→ LCD / UART 輸出，並整合按鍵與 UART 指令處理。 |

### B. 週邊驅動與建置／監控工具

| 檔案 | 用途說明 |
| :--- | :--- |
| [`src/board.h`](src/board.h) / [`src/board.c`](src/board.c) | GPIO 初始化（LED2 `P4.0`、按鍵 S1 `P1.2` / S2 `P2.6`、解除 `LOCKLPM5`）、Timer0_A 毫秒延遲（ACLK 32768 Hz / 8）、軟體 BOR（`PMMCTL0 = PMMPW \| PMMSWBOR`）。 |
| [`src/uart.h`](src/uart.h) / [`src/uart.c`](src/uart.c) | eUSCI_A0 Backchannel UART 驅動（`P1.0` / `P1.1`，9600 8N1），提供文字、數字、16-bit hex、溫度單位格式化輸出與非阻塞接收。 |
| [`src/lcd.h`](src/lcd.h) / [`src/lcd.c`](src/lcd.c) | 板載 `LCD_E`（FH-1138P 6 字元段碼顯示）驅動，不依賴全域應用狀態，透過參數控制單位、`REC` 與 `!` 圖示。 |
| [`Makefile`](Makefile) | Linux `msp430-elf-gcc` 建置、TI 內建 `gdb_agent_console` + `msp430-elf-gdb` 燒錄／讀取 FRAM 與 `monitor` 啟動腳本。 |
| [`scripts/monitor.py`](scripts/monitor.py) | 跨平台串列埠自動重連監控腳本（僅用 Python 標準函式庫）；Linux 優先透過 `/sys/class/tty/ttyACM*/device/interface` 辨識 `MSP Application UART`。 |

---

## 3. 硬體腳位配置與 LCD 顯示說明

| 腳位 / 區段 | 用途 | 備註 |
| :--- | :--- | :--- |
| `P4.0` | **LED2（綠燈）— 過熱警示** | 因 MSP-EXP430FR4133 上 **`P1.0` 同時連接 LED1 與 Backchannel UART `UCA0TXD`**，改用獨立無衝突的 `P4.0`（LED2）作為過熱指示燈。 |
| `P1.0` / `P1.1` | eUSCI_A0 UART（TXD / RXD） | 經 eZ-FET 轉 USB 虛擬串列埠（Linux `/dev/ttyACM*`，`MSP Application UART`，9600 8N1）。 |
| `P1.2` | 按鍵 **S1**（短按／長按） | **短按**：循環切換 LCD 顯示畫面（當下溫度 → 上次 FRAM 復原溫度 → 過熱門檻）。<br>**長按（約 0.8 秒）**：切換 **°C / °F** 單位（寫入 FRAM，斷電保留）。 |
| `P2.6` | 按鍵 **S2**（短按／長按） | **短按**：切換過熱門檻（`28.0 °C` 至 `12.0 °C`，每次 `-2.0 °C` 循環）並切到門檻畫面。<br>**長按（約 2.0 秒）**：清除 FRAM 並重設狀態。 |
| `L0–L26`, `L36–L39` | 板載 `LCD_E`（FH-1138P 6 字元段碼螢幕） | 內部 32768 Hz ACLK（REFO）與內建 charge pump（`VLCD_6` ≈ 2.96V）驅動 4-mux 段碼顯示。 |
| `0x1800–0x19FF` | Data FRAM（`INFOMEM` / `.infoA`） | 512 bytes，放置 A/B `FramRecord`（v3，含 `commit_gen` 與 `unit_f`）與 8 筆歷史紀錄。 |

### LCD 畫面格式

- **當下溫度**：`  20.5°C`（或 `  68.9°F`）
- **上次溫度（斷電前從 FRAM 復原）**：`L 21.0°C`（有復原紀錄時亮 `REC` 圖示；無紀錄時顯示 `L --.-°C`）
- **過熱門檻**：`T 24.0°C`（或 `T 75.2°F`）
- **開機復原保留畫面（約 3 秒）**：`R 21.0°C`（同時亮 `REC` 圖示；期間若按 S1 / S2 會立即切換）
- **過熱警示圖示**：超過門檻時，綠燈 **LED2** 與 LCD **`!` 驚嘆號圖示**同步亮起。

---

## 4. 建置、燒錄與 Demo 操作指南

### 常用指令

```bash
make            # 編譯並連結產生 build/temp_fram.elf
make flash      # 透過 gdb_agent_console + msp430-elf-gdb 燒錄至 MSP430FR4133
make monitor    # 啟動自動重連 UART 監控 (9600 8N1)
make dump-fram  # 透過 JTAG 直接讀取 Data FRAM (0x1800 起 128 bytes)
make clean      # 清除 build/ 建置產物
```

若工具鏈未安裝於 `/opt/ti/msp430-gcc` 或 `~/ti/msp430-gcc`，可手動指定：

```bash
make MSP430_GCC_DIR=/your/path/to/msp430-gcc
```

> **提示**：`make dump-fram` 會透過 debug probe 存取晶片，建議先關閉 `make monitor` 再執行。

### 互動指令與實體按鍵

在 `make monitor` 執行中可輸入單字元指令（按 Enter 送出）：

- `+` / `=`：過熱閾值 **+1.0 °C**（上限 `28.0 °C`）
- `-` / `_`：過熱閾值 **-1.0 °C**（下限 `12.0 °C`）
- `m` / `M`：循環切換 LCD 顯示畫面（同 S1 短按）
- `u` / `U`：切換 **°C / °F** 單位並寫入 FRAM（同 S1 長按）
- `r` / `R`：印出 FRAM Dump（Slot A/B 內容、單位、checksum 與最近 8 筆歷史）
- `c` / `C`：清除 FRAM 並重置為初始狀態
- `b` / `B`：觸發軟體 BOR 重啟（`PMMCTL0 = PMMPW | PMMSWBOR`）

實體按鍵（**可完全不接電腦單機展示**）：
- **S1 短按**：切換 LCD 畫面（當下溫度 → 上次 FRAM 復原溫度 → 過熱門檻）
- **S1 長按（約 0.8 秒）**：切換 **°C / °F** 並存入 FRAM
- **S2 短按**：調整過熱門檻（`28.0 °C` ↔ `12.0 °C`，步進 `-2.0 °C`）並顯示門檻畫面
- **S2 長按（約 2.0 秒）**：清除 FRAM 回到初始狀態

### 實體拔線斷電回復測試步驟

1. 執行 `make monitor`（或直接看開發板 LCD），觀察當下溫度與狀態。
2. （選用）長按 **S1** 切換成 `°F`、或短按 **S2** 調低門檻（亦可用手指按壓 MSP430 晶片升溫），確認 **LED2 綠燈**與 LCD **`!`** 驚嘆號同步亮起。
3. 直接**拔掉 USB 線**讓開發板完全斷電，等待數秒。
4. **重新插上 USB 線**：
   - LCD 會立即顯示 `R XX.X°C`（或 `°F`，且亮起 `REC` 圖示）約 3 秒；之後可短按 **S1** 隨時切回 `L XX.X°C/F` 查看斷電前復原的溫度。
   - `make monitor` 會自動重連並顯示 `[RECOVERY]` 與 3 秒 `[RECOVERY-HOLD]` 訊息，確認最後一筆溫度、序號、閾值、單位（°C / °F）與 LED2 狀態皆從 FRAM 正確復原，且 `boot` 次數 +1、`seq` 接續累加。
5. （選用）關閉 `make monitor` 後執行 `make dump-fram`，直接檢視 `0x1800` 的原始 FRAM 內容（開頭 `45 54 03 00` 即為小端序 `0x5445` magic 與 `0x0003` version）。
