# Wi-Fi Prediction Device (M5Stack Core Version)

A covert mentalism device built on the **M5Stack Core (ESP32-S3)** that broadcasts thought-of cards, words, or numbers as real, discoverable Wi-Fi network names (SSIDs). Spectators take out their own phones, open **Settings → Wi-Fi**, and see the prediction waiting in their network list.

---

## What's in this Project

1. **`firmware/wifi_prediction_core.ino`**:
   The Arduino sketch to flash onto your M5Stack Core via USB-C.
   - **Bluetooth LE Receiver:** Disguised as a common fitness or tracker device (`Tile_8F2A`).
   - **Wi-Fi Beacon Transmitter:** Injects 802.11 beacon frames so spectators' phones see the networks passively without ever connecting.
   - **Performer Screen & Haptics:** Displays the current prediction and battery status on the 2-inch screen (or dims black for stealth), and gives a silent haptic vibration when a prediction is locked in.
   - **Auto-Shutoff Timer:** Broadcasts for 2 minutes and automatically shuts off to preserve battery life.

2. **`web-controller/index.html`**:
   A clean, mobile-first Web Bluetooth controller you can host on Vercel or open directly in **Aura Browser** or **Bluefy** on your iPhone.
   - Connects to the Core with one tap.
   - Quick-pick playing card picker (Rank + Suit).
   - Custom prediction text input (multi-line supported).
   - "STOP Broadcast" emergency button.
