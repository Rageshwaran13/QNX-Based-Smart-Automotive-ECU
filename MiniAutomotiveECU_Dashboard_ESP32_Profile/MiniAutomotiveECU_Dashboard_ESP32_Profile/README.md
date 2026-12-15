# Mini Automotive ECU Dashboard (QNX target profile)

This is a runnable Vite + React dashboard project. It includes `package.json` and supports direct ESP32 USB serial telemetry in Chrome or Microsoft Edge using the Web Serial API.

## Run on Windows

1. Install Node.js LTS if it is not already installed.
2. Extract this ZIP to a normal folder, for example `C:\Users\<you>\Downloads\MiniAutomotiveECU_Dashboard_QNX_Profile`.
3. Open PowerShell in that extracted folder (the folder containing `package.json`).
4. Run:

```powershell
npm install
npm run dev
```

5. Open the local URL printed by Vite, usually `http://127.0.0.1:5173/`, in current Chrome or Edge.
6. Upload `Mini_Automotive_ECU_Full_Fixed_USB_JSON.ino` to the ESP32-WROOM-32.
7. Close Arduino Serial Monitor and Serial Plotter. A serial port can only be opened by one application at a time.
8. Click **CONNECT USB**, select the ESP32 / CP210x serial device in the browser picker, and use 115200 baud.

## Telemetry format

The dashboard expects one JSON object per line (newline-terminated), matching the USB JSON telemetry emitted by the updated ESP32 sketch. It recognizes `tempC`/`temperature`, `rpm`, `rpmTarget`/`rpmThreshold`, `fanVoltage`/`voltage`, `fanCurrentA`/`current`, `fanPowerW`/`power`, `fanPwm`/`fanPWM`/`fanPercent`, `ignition`, `fan`, `mode`, `ecuState`, `source`, and `fault`.

## ESP32-only operation

When neither a DS18B20 temperature sensor nor an INA219 current sensor is detected at boot, the ESP32 automatically starts its internal ECU operating profile. It continuously updates RPM, temperature, fan command, voltage, current, power and ECU state, then streams those values through the same USB JSON serial interface. The dashboard identifies this stream as **ESP32 ECU PROFILE**. No external sensor wiring is required for this operating profile.

When both sensors are detected, the firmware uses the connected sensor readings. Reboot the ESP32 after changing the connected hardware so it can select the correct operating mode at startup.

## Connection behaviour

- USB connection state is based on the browser serial port being open, not on telemetry freshness.
- The ESP32 sends newline-terminated JSON frames over USB at approximately four frames per second.
- If frames pause while the port is still open, the dashboard keeps **CONNECTED** and retains the last received values.
- Sensor diagnostics are displayed separately from the USB link state.
- A real physical USB unplug or a user disconnect changes the link indicator to **DISCONNECTED**.

## QNX integration honesty / current scope

The header identifies the intended target profile as **QNX SDP 8.0 · x86_64**. This standalone USB mode currently reads ESP32 telemetry directly in the Windows browser; that by itself does **not** prove that the QNX application processed the data. To demonstrate actual QNX runtime integration, deploy and run the QNX ECU application in the QNX VM, route ESP32 telemetry through that QNX application, and make the dashboard display the QNX-generated response/telemetry. Do not describe the direct USB mode as QNX-executed telemetry until that route is implemented and verified.

## Build production bundle

```powershell
npm run build
```

The generated static site is written to `dist/`.
