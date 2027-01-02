# 芭樂園智慧綠光驅蛾裝置（土壤濕度連動）

讓綠光驅蛾燈依「日落時間」與「現場光照」自動開關，減少吸果夜蛾危害芭樂；同時監測土壤水分，缺水時在儀表板提醒澆水。

![系統架構圖](docs/architecture.png)

## 功能

| 編號 | 功能 | 說明 |
|---|---|---|
| R1 | 環境感測 | 環境光、燈旁光、土壤濕度、溫濕度定時上傳 |
| R2 | 日落比對 | 以 NOAA 公式計算日出日落，並與中央氣象署日沒時刻比對 |
| R3 | 自動開燈 | 已過日落，且環境光讀值連續 5 分鐘 > 800 |
| R4 | 自動關燈 | 接近日出，或讀值連續 5 分鐘 < 650（開、關門檻分開，防閃爍） |
| R5 | 自我校正 | 用最近 3 天「實際天暗 − 日落」平均，預測隔天開燈時間 |
| R6 | 異常備援 | 環境光感測器異常時改用「日落＋校正值」開關燈；開燈 10 秒後燈旁沒變亮即回報燈具異常 |
| R7 | 手動模式與事件記錄 | 儀表板開燈／關燈／回到自動，事件存成 CSV |
| R8 | Node-RED 儀表板 | 即時值、歷史曲線、按鈕、事件表、日落比對表 |
| A1 | 土壤濕度連動 | 讀值 > 900 缺水提醒，< 850 解除 |

## 軟體流程

![軟體流程圖](docs/flowchart_horizontal.png)

## 儀表板與 MQTT 傳輸

![儀表板畫面](docs/dashboard.png)

以 HiveMQ 網頁用戶端訂閱 `guava7/#`，可看到 Wokwi 模擬時 Pico W 發佈的即時訊息：

![MQTT 傳輸畫面](docs/mqtt_test.png)

Wokwi 模擬專案：https://wokwi.com/projects/484206318454713345

## 硬體與接線

| 元件 | 接腳（Grove Shield） |
|---|---|
| Raspberry Pi Pico W ＋ Grove Shield for Pi Pico | — |
| 光敏電阻模組（環境光） | A0（GP26） |
| 光敏電阻模組（燈旁確認） | A1（GP27） |
| 土壤濕度探針＋比較器模組 | A2（GP28） |
| DHT11 溫濕度感測器 | D16（GP16） |
| WS2812 12 燈 LED 環 | D18（GP18） |
| 1 路繼電器（控制燈環 5 V 電源） | D20（GP20） |
| Grove OLED 128×64 | I2C0（GP8、GP9） |

Wokwi 沒有 DHT11 與土壤濕度模組，模擬時分別以 DHT22 與可變電阻代替（程式中 `DHT_TYPE` 可切換）。

![接線圖](docs/wiring.png)

## 資料夾內容

```
firmware/    Pico W 主程式（guava_main.ino）、Wokwi 接線（diagram.json）、函式庫清單（libraries.txt）
node-red/    Node-RED 流程（guava_flow.json，需自行填入氣象署授權碼）
data/        Wokwi 模擬 12/19–12/23 的事件紀錄、日落比對與序列埠原始輸出（sim_log_1223.txt）
docs/        系統架構圖（architecture）、接線圖（wiring）、軟體流程圖（flowchart）、儀表板畫面（dashboard）、連續運作圖表（test_chart）
```

## 執行方式

### 1. Wokwi 模擬（Pico W）
1. 在 [wokwi.com](https://wokwi.com/) 建立 Raspberry Pi Pico W（Arduino）專案。
2. 把 `firmware/` 裡的 `guava_main.ino`、`diagram.json`、`libraries.txt` 貼到對應分頁。
3. 按下執行。模擬時間從 2026-12-19 15:00 開始，1 秒＝5 分鐘。
4. 序列監視器可輸入指令：`on`／`off`／`auto`（手動開關、回到自動）、`f`（模擬環境光感測器故障）、`l`（模擬燈具故障）。

實體裝置：把程式開頭的 `SIM_MODE` 改成 `0`，`DHT_TYPE` 改成 `DHT11`，並填入自己的 Wi-Fi 帳密。

### 2. Node-RED 儀表板
1. 安裝 Node.js 與 Node-RED，再從「管理控制板」安裝 `@flowfuse/node-red-dashboard`。
2. 匯入 `node-red/guava_flow.json`。
3. 在「組氣象署網址（填授權碼）」節點把 `請填入氣象署授權碼` 換成自己在[氣象資料開放平臺](https://opendata.cwa.gov.tw/)申請的授權碼。**授權碼不要上傳到 GitHub。**
4. 部署後開啟 `http://127.0.0.1:1880/dashboard`。

裝置與 Node-RED 透過公開的 MQTT broker（`broker.hivemq.com`）溝通，主題前綴為 `guava7/`：

| 主題 | 方向 | 內容 |
|---|---|---|
| `guava7/sensor` | 裝置 → Node-RED | 感測數值（JSON） |
| `guava7/event` | 裝置 → Node-RED | 開關燈、故障、缺水等事件 |
| `guava7/sun` | 裝置 → Node-RED | 當天計算的日出日落 |
| `guava7/cmd` | Node-RED → 裝置 | 儀表板按鈕指令 on / off / auto |

## 測試結果（Wokwi 模擬，12/19 15:00–12/23 04:33）

- 連續運作約 3.5 天，171 筆感測資料、18 筆事件。
- 程式計算的日落與氣象署屏東縣日沒相差 0–1 分鐘（5 天）。
- 自我校正：前 3 天預測天暗誤差 −1、−1、−2 分鐘；12/22 天色較晚暗，誤差 +6 分鐘。
- 感測器故障、燈具異常與缺水都能在儀表板即時通知。

![連續運作圖表](docs/test_chart.png)

限制：目前為模擬驗證，光照以 ADC 讀值（0–1023，越大越暗）表示，尚未在果園實測驅蛾效果。
