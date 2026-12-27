# Lab 2 Part 2 — MSP430FR4133 FRAM 溫度擷取與斷電回復

本專案對應 [Lab 2.pdf](Lab%202.pdf) 第 2 頁的 **Part 2: Collecting and Processing Temperature Data on MSP430 FR4133 using FRAM (50%)**。

---

## 1. 專案現況

- **硬體狀態**：已連接並辨識 **TI MSP-EXP430FR4133 LaunchPad**（`MSP430FR4133 [FRAM]`）。
  - Debug 介面：`/dev/cu.usbmodem101`
  - Backchannel UART：`/dev/cu.usbmodem103`（9600 baud, 8N1）
- **韌體狀態**：已完成編譯、燒錄（共 **9,078 bytes**，含板載 `LCD_E` 顯示、°C / °F 單位切換與 S1 / S2 短長按介面）並通過端對端實機驗證：
  - 成功讀取晶片出廠 TLV 校準值（本板：`Cal30=681`、`Cal85=809`），室溫換算約 `18.4–21.8 °C`（`65.1–71.2 °F`）。
  - 每次量測後立即寫入 Data FRAM（`0x1800` 起，record schema v3 含 `commit_gen` 單調遞增世代計數與 `unit_f` 單位設定），透過 `make dump-fram`（JTAG 直接讀記憶體）確認 `0x5445` magic、version `0x0003`、Slot A/B 與歷史環形緩衝區皆已寫入。
  - 實測同 `seq` 邊界條件（`seq=#1` 寫入 Slot B 後立即以 `u` 切換 `°F` 寫入 Slot A、再於下一次採樣前立即執行軟體 BOR 重啟 `PMMSWBOR`），開機正確依 `commit_gen` 選出 Slot A 並同時復原溫度與單位：`Boot #2 | Active FRAM Slot: B | Unit: F | [RECOVERY] seq=#1 | raw=654 | temp=65.1 F | thr=77.0 F | unit=F | LED2=OFF (NORMAL)`（先前亦已驗證調低閾值觸發 `OVERHEAT (LED2=ON)` 後 BOR 復原）。
- **板載 LCD 狀態**：**已啟用 `LCD_E`（FH-1138P 6 字元段碼顯示）**。雖然 [Lab 2.pdf](Lab%202.pdf) Part 2 本身只要求觸發 LED 警示過熱，為方便不接電腦單機展示，已額外加入 LCD 溫度顯示、°C / °F 單位切換與 `REC` / `!` 圖示提示。
- **編譯與燒錄環境（Apple Silicon 原生）**：
  - 本機為 `arm64` Mac 且未安裝 Rosetta 2 與 TI Code Composer Studio (CCS)。
  - 改採原生 ARM64 工具鏈：Homebrew LLVM `clang --target=msp430` + `ld.lld` 進行交叉編譯與連結，並以 `mspdebug tilib` 搭配本機編譯的原生 `arm64` TI MSP Debug Stack（`/opt/homebrew/lib/libmsp430.dylib`）進行燒錄與記憶體讀取。

---

## 2. 檔案分類：哪些才是真正跟 Lab 2 Part 2 有關的程式碼？

由於本機未使用 TI CCS IDE（原本會自動提供開機啟動碼、C runtime、linker script），專案中除了作業核心程式碼外，還包含少量工具鏈配套檔案。閱讀程式碼或撰寫報告時可依下列分類區分：

### A. 核心 Lab 實作程式碼（撰寫報告與檢視作業邏輯重點）

真正實作 Lab 2 Part 2 要求的邏輯全部集中在 **[`src/main.c`](src/main.c)**，對應題目 5 個評分項目（各 10 分）：

| 評分項目 | `src/main.c` 對應函式 | 實作重點 |
| :--- | :--- | :--- |
| **1. 設定內部溫度感測器並週期讀取 (10 pts)** | `initTemperatureSensor()`<br>`readTemperature()`<br>`readTemperatureFiltered()`<br>`rawToCelsiusX10()` | `Lab 2.pdf` 範例骨架使用 `ADC12`（`ADC12CTL0`、`ADC12INCH_10` 等），但 **MSP430FR4133 實際為 10-bit ADC**：透過 `PMMCTL2 \|= INTREFEN \| TSENSOREN` 開啟 1.5V 參考電壓與溫度感測器，使用通道 `ADCINCH_12`、`ADCSHT_8`（256 週期採樣保持）、4 次平均濾波，並以出廠 TLV 校準值（`0x1A1A` 30°C / `0x1A1C` 85°C）換算為攝氏溫度（0.1°C 解析度）。 |
| **2. FRAM 即時儲存 (10 pts)** | `saveTemperatureToFRAM()`<br>`writeRecordToFRAM()`<br>`persistSettingsToFRAM()`<br>`unlockDataFRAM()`<br>`lockDataFRAM()` | 將 `FramStorage` 放在 Data FRAM（`INFOMEM` / `.infoA` @ `0x1800–0x19FF`）。寫入前以 `SYSCFG0 = FWPW \| PFWP` 僅解鎖 Data FRAM（維持 Program FRAM 寫入保護），採用 **A/B 雙緩衝（ping-pong）+ `commit_gen` 單調遞增世代計數 + 16-bit Checksum（`computeChecksum()`）+ 最後寫入 Magic `0x5445`** 的原子提交設計，避免寫入中途斷電造成資料損毀；record v3 亦持久化 `unit_f`（°C / °F 偏好），並保存最近 8 筆歷史紀錄（`FRAM_HISTORY_LEN = 8`）。 |
| **3. 斷電回復機制 (10 pts)** | `recoverFromFRAM()`<br>`main()` 開機回復流程 | 開機後、**在進行任何新的 ADC 量測前**，先檢查 Slot A/B 的 magic、version 與 checksum，選出 **`commit_gen` 最新**的有效紀錄（避免相同 `seq` 的設定更新被誤判為舊資料），復原溫度／閾值／單位／開機次數並遞增 `boot_count`（保留原始溫度讀值不覆蓋），立即套用 LED2 與 LCD（顯示 `R XX.X°C/F` 與 `REC` 圖示）約 3 秒，同時於 UART 輸出 `[RECOVERY]` 與 `[RECOVERY-HOLD]` 訊息。 |
| **4. 溫度資料應用 (10 pts)** | `processTemperatureFromFRAM()`<br>`setOverheatLED()`<br>`refreshOverheatState()` | 每次量測寫入後皆**重新從 FRAM 讀回**最新有效資料，與閾值（預設 `25.0 °C` / `77.0 °F`）比較；若 `temp_c_x10 >= threshold_c_x10` 則點亮開發板 **LED2（綠燈，`P4.0`）** 並在 LCD 點亮 **`!` 驚嘆號圖示**警示過熱。 |
| **5. 斷電與回復展示支援 (10 pts)** | `handleInput()`<br>`initLCD()` / `clearLCD()`<br>`lcdDisplayTemp()` / `updateLCD()`<br>`printFRAMDump()` / `printRecoveryBanner()` | 提供板載 LCD 三畫面顯示（當下溫度／斷電前 FRAM 復原溫度／過熱門檻）、°C / °F 單位切換、非阻塞式 S1 / S2 短長按操作，以及 UART 即時狀態輸出與互動指令（`+` / `-` / `m` / `u` / `r` / `c` / `b`）。 |

> **補充說明（`src/main.c` 內的非核心輔助函式）**
> 由於目前未連結標準 `libc` / `libgcc`，`src/main.c` 內有幾個函式屬於**環境／展示輔助**，非 Lab 題目邏輯本身：
> - 基礎記憶體與 32-bit 整數運算：`memcpy`、`u32_mul`、`i32_mul`、`u32_divmod`、`i32_div_round`、`celsiusX10ToUnitX10`
> - 板載 LCD 顯示驅動（非 Lab 必選）：`initLCD`、`clearLCD`、`lcdShowChar`、`lcdDisplayTemp`、`updateLCD`、`displayModeName`
> - UART 串列通訊與輸出：`initUART`、`uartPutChar`、`uartPrint`、`uartPrintU32`、`uartPrintHex16`、`uartPrintTempUnit`、`uartTryGetChar`

### B. 環境與工具鏈配套檔案（非 Lab 核心邏輯）

下列檔案是為了在沒有 TI CCS / `msp430-elf-gcc` 的 Apple Silicon 環境下完成編譯、燒錄與測試而準備的配套。若改用 TI CCS 建立 MSP430FR4133 專案，則不需要這些檔案（僅需將 `src/main.c` 的 `.infoA` section attribute 換成 TI 編譯器的 `#pragma PERSISTENT`）：

| 檔案 / 目錄 | 用途說明 |
| :--- | :--- |
| [`src/startup.S`](src/startup.S) | 裸機啟動碼（設定 `SP`、關閉 Watchdog、初始化 `.data`/`.bss`、註冊 `0xFFFE` Reset Vector，且不覆寫 Data FRAM `.infoA`）＋ 3 個編譯器需要的 MSP430 EABI 運算 helper（`__mspabi_mpyi`、`__mspabi_slll`、`__mspabi_srll`），用來替代 GCC 內建的 `crt0.o` 與 `libgcc.a`。 |
| [`src/msp430fr4133_lld.ld`](src/msp430fr4133_lld.ld) | 以 TI 官方 `support/msp430fr4133.ld` 為基礎，僅修改 2 處以相容 `ld.lld`：`PROVIDE(__stack = ...)` 與 `KEEP(*(.infoA .infoA.*))`。 |
| `support/` | 未修改的 TI 官方 `msp430-gcc-support-files` v1.212 標頭檔與 linker script（`msp430.h`、`msp430fr4133.h`、`in430.h`、`iomacros.h`、`msp430fr4133.ld`、`msp430fr4133_symbols.ld`）。 |
| [`Makefile`](Makefile) | 建置、燒錄、讀取 FRAM 與啟動 UART 監控的自動化腳本。 |
| [`scripts/monitor.py`](scripts/monitor.py) | 電腦端 Python 串列埠監控工具（僅用標準函式庫，9600 8N1），拔插 USB 模擬斷電時會自動等待並重連。 |

---

## 3. 硬體腳位配置與 LCD 顯示說明

| 腳位 / 區段 | 用途 | 備註 |
| :--- | :--- | :--- |
| `P4.0` | **LED2（綠燈）— 過熱警示** | 因 MSP-EXP430FR4133 上 **`P1.0` 同時連接 LED1 與 Backchannel UART `UCA0TXD`**，改用獨立無衝突的 `P4.0`（LED2）作為過熱指示燈，以保留 UART 輸出功能。 |
| `P1.0` / `P1.1` | eUSCI_A0 UART（TXD / RXD） | 經 eZ-FET 轉 USB 虛擬串列埠（`/dev/cu.usbmodem103`，9600 8N1）。 |
| `P1.2` | 按鍵 **S1**（短按／長按） | **短按**：循環切換 LCD 顯示畫面（當下溫度 → 上次 FRAM 復原溫度 → 過熱門檻）。<br>**長按（約 0.8 秒）**：切換 **°C / °F** 單位（設定會寫入 FRAM，斷電後保留）。 |
| `P2.6` | 按鍵 **S2**（短按／長按） | **短按**：切換過熱門檻（`32.0 °C` 至 `18.0 °C`，每次 `-2.0 °C` 循環）並切到門檻畫面。<br>**長按（約 2.0 秒）**：清除 FRAM 並重設狀態。 |
| `L0–L26`, `L36–L39` | 板載 `LCD_E`（FH-1138P 6 字元段碼螢幕） | 以內部 32768 Hz ACLK（REFO）與內建 charge pump（`VLCD_6` ≈ 2.96V）驅動 4-mux 段碼顯示。 |
| `0x1800–0x19FF` | Data FRAM（`INFOMEM` / `.infoA`） | 512 bytes，放置 A/B `FramRecord`（v3，含 `commit_gen` 與 `unit_f`，共 52 bytes）與 8 筆歷史紀錄（總計 152 bytes）。 |

### LCD 畫面格式

- **當下溫度**：`  20.5°C`（或 `  68.9°F`）
- **上次溫度（斷電前從 FRAM 復原）**：`L 21.0°C`（有復原紀錄時亮 `REC` 圖示；無紀錄時顯示 `L --.-°C`）
- **過熱門檻**：`T 25.0°C`（或 `T 77.0°F`）
- **開機復原保留畫面（約 3 秒）**：`R 21.0°C`（同時亮 `REC` 圖示；期間若按 S1 / S2 會立即切換）
- **過熱警示圖示**：超過門檻時，綠燈 **LED2** 與 LCD **`!` 驚嘆號圖示**會同步亮起。

---

## 4. 建置、燒錄與 Demo 操作指南

### 常用指令

```bash
make            # 編譯並連結產生 build/temp_fram.elf
make flash      # 透過 mspdebug tilib 燒錄至 MSP430FR4133
make monitor    # 啟動自動重連 UART 監控 (9600 8N1)
make dump-fram  # 透過 JTAG 直接讀取 Data FRAM (0x1800 起 128 bytes)
make clean      # 清除 build/ 建置產物
```

> **提示**：`make dump-fram` 會透過 debug probe 存取晶片，建議先關閉 `make monitor` 再執行。

### 互動指令與實體按鍵

在 `make monitor` 執行中可輸入單字元指令（按 Enter 送出）：

- `+` / `=`：過熱閾值 **+1.0 °C**（上限 `60.0 °C`）
- `-` / `_`：過熱閾值 **-1.0 °C**（下限 `15.0 °C`）
- `m` / `M`：循環切換 LCD 顯示畫面（同 S1 短按）
- `u` / `U`：切換 **°C / °F** 單位並寫入 FRAM（同 S1 長按）
- `r` / `R`：印出 FRAM Dump（Slot A/B 內容、單位、checksum 與最近 8 筆歷史）
- `c` / `C`：清除 FRAM 並重置為初始狀態
- `b` / `B`：觸發軟體 BOR 重啟（`PMMCTL0 = PMMPW | PMMSWBOR`）

實體按鍵（**可完全不接電腦單機展示**）：
- **S1 短按**：切換 LCD 畫面（當下溫度 → 上次 FRAM 復原溫度 → 過熱門檻）
- **S1 長按（約 0.8 秒）**：切換 **°C / °F** 並存入 FRAM
- **S2 短按**：調整過熱門檻（`32.0 °C` ↔ `18.0 °C`，步進 `-2.0 °C`）並顯示門檻畫面
- **S2 長按（約 2.0 秒）**：清除 FRAM 回到初始狀態

### 實體拔線斷電回復測試步驟

1. 執行 `make monitor`（或直接看開發板 LCD），觀察當下溫度與狀態。
2. （選用）長按 **S1** 切換成 `°F`、或短按 **S2** 調低門檻（亦可用手指按壓 MSP430 晶片升溫），確認 **LED2 綠燈**與 LCD **`!`** 驚嘆號同步亮起。
3. 直接**拔掉 USB 線**讓開發板完全斷電，等待數秒。
4. **重新插上 USB 線**：
   - LCD 會立即顯示 `R XX.X°C`（或 `°F`，且亮起 `REC` 圖示）約 3 秒；之後可短按 **S1** 隨時切回 `L XX.X°C/F` 查看斷電前復原的溫度。
   - 若有開啟 `make monitor`，程式會自動重連並顯示 `[RECOVERY]` 與 3 秒 `[RECOVERY-HOLD]` 訊息，確認最後一筆溫度、序號、閾值、單位（°C / °F）與 LED2 狀態皆從 FRAM 正確復原，且 `boot` 次數 +1、`seq` 接續累加。
5. （選用）關閉 `make monitor` 後執行 `make dump-fram`，直接檢視 `0x1800` 的原始 FRAM 內容（開頭 `45 54 03 00` 即為小端序 `0x5445` magic 與 `0x0003` version）。
