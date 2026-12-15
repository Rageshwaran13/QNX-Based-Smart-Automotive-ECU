import React, { useEffect, useMemo, useRef, useState } from 'react';
import { createRoot } from 'react-dom/client';
import './style.css';

const EMPTY = {
  tempC: null, rpm: null, rpmTarget: null, fanVoltage: null,
  fanCurrentA: null, fanPowerW: null, fanPwm: null,
  ignition: false, fan: false, mode: '—', ecuState: 'WAITING',
  fault: 'No telemetry received', fanReason: 'Waiting for ESP32 telemetry'
};

const NAV = [
  ['Overview', '01'], ['Live Telemetry', '02'], ['Actuator Control', '03'],
  ['Diagnostics', '04'], ['Event Log', '05'], ['Configuration', '06']
];

function numberOrNull(...values) {
  for (const value of values) {
    if (value !== undefined && value !== null && value !== '') {
      const n = Number(value);
      if (Number.isFinite(n)) return n;
    }
  }
  return null;
}

function normalizeFrame(raw) {
  return {
    tempC: numberOrNull(raw.tempC, raw.temperature),
    rpm: numberOrNull(raw.rpm),
    rpmTarget: numberOrNull(raw.rpmTarget, raw.rpmThreshold),
    fanVoltage: numberOrNull(raw.fanVoltage, raw.voltage),
    fanCurrentA: numberOrNull(raw.fanCurrentA, raw.current),
    fanPowerW: numberOrNull(raw.fanPowerW, raw.power),
    fanPwm: numberOrNull(raw.fanPwm, raw.fanPWM, raw.fanPercent),
    ignition: Boolean(raw.ignition),
    fan: Boolean(raw.fan),
    mode: String(raw.mode ?? 'AUTO').toUpperCase(),
    ecuState: String(raw.ecuState ?? 'UNKNOWN').toUpperCase(),
    fault: String(raw.fault ?? 'NONE'),
    fanReason: String(raw.fanReason ?? '—'),
    source: String(raw.source ?? 'ESP32 USB SERIAL').replaceAll('_', ' '),
    receivedAt: new Date()
  };
}

function fmt(value, digits = 1, suffix = '') {
  return value === null || value === undefined ? '—' : `${Number(value).toFixed(digits)}${suffix}`;
}

function timeStamp(date) {
  return date ? date.toLocaleTimeString([], { hour12: false }) : '—';
}

function Icon({ type }) {
  const paths = {
    grid: <><rect x="3" y="3" width="7" height="7" rx="1"/><rect x="14" y="3" width="7" height="7" rx="1"/><rect x="3" y="14" width="7" height="7" rx="1"/><rect x="14" y="14" width="7" height="7" rx="1"/></>,
    pulse: <polyline points="2 12 6 12 9 5 13 19 16 12 22 12"/>,
    fan: <><circle cx="12" cy="12" r="2"/><path d="M12 10c-1-7 5-8 7-5 2 3-1 5-5 7M14 12c7-1 8 5 5 7-3 2-5-1-7-5M12 14c1 7-5 8-7 5-2-3 1-5 5-7M10 12c-7 1-8-5-5-7 3-2 5 1 7 5"/></>,
    shield: <><path d="M12 22s8-4 8-11V5l-8-3-8 3v6c0 7 8 11 8 11z"/><path d="m9 12 2 2 4-4"/></>,
    list: <><path d="M8 6h13M8 12h13M8 18h13"/><path d="M3 6h.01M3 12h.01M3 18h.01"/></>,
    sliders: <><path d="M4 21v-7M4 10V3M12 21v-9M12 8V3M20 21v-5M20 12V3"/><path d="M1 14h6M9 8h6M17 16h6"/></>,
    plug: <><path d="M8 3v5M16 3v5M6 8h12v3a6 6 0 0 1-6 6h0a6 6 0 0 1-6-6V8zM12 17v4"/></>,
    activity: <><path d="M3 12h4l3-8 4 16 3-8h4"/></>
  };
  return <svg viewBox="0 0 24 24" aria-hidden="true" fill="none" stroke="currentColor" strokeWidth="1.7" strokeLinecap="round" strokeLinejoin="round">{paths[type] || paths.grid}</svg>;
}

function Chart({ points, metric }) {
  const config = {
    rpm: { title: 'ENGINE SPEED', unit: 'rpm', max: Math.max(3000, ...points.map(p => p.rpm ?? 0)), get: p => p.rpm },
    tempC: { title: 'ENGINE SURFACE TEMPERATURE', unit: '°C', max: Math.max(120, ...points.map(p => p.tempC ?? 0)), get: p => p.tempC },
    fanCurrentA: { title: 'FAN BRANCH CURRENT', unit: 'A', max: Math.max(5, ...points.map(p => p.fanCurrentA ?? 0)), get: p => p.fanCurrentA }
  }[metric];
  const vals = points.map(p => config.get(p)).filter(v => v !== null && v !== undefined && Number.isFinite(v));
  const maxVal = Math.max(config.max, 1);
  const minVal = 0;
  const path = points.map((p, i) => {
    const v = config.get(p);
    if (v === null || v === undefined) return null;
    const x = 20 + (i / Math.max(points.length - 1, 1)) * 940;
    const y = 250 - ((v - minVal) / (maxVal - minVal)) * 210;
    return `${i === 0 || !points.slice(0, i).some(q => config.get(q) != null) ? 'M' : 'L'} ${x.toFixed(1)} ${y.toFixed(1)}`;
  }).filter(Boolean).join(' ');
  const current = vals.length ? vals[vals.length - 1] : null;
  return <div className="chart-wrap">
    <div className="chart-topline"><div><div className="eyebrow">LIVE ECU TELEMETRY TRACE</div><div className="muted small">Rolling sample window · incoming ESP32 serial frames</div></div><div className="chart-value">{fmt(current, metric === 'fanCurrentA' ? 3 : 1)} <span>{config.unit}</span></div></div>
    <svg className="chart" viewBox="0 0 980 290" preserveAspectRatio="none" role="img" aria-label={`${config.title} telemetry chart`}>
      {[40, 92, 145, 198, 250].map(y => <line key={y} x1="20" y1={y} x2="960" y2={y} className="gridline"/>)}
      <text x="12" y="31" className="axis-label">{Math.round(maxVal)}</text>
      <text x="12" y="252" className="axis-label">0</text>
      {path && <path d={path} className="trace"/>}
      {points.length > 0 && current !== null && <circle cx="960" cy={250 - (current / maxVal) * 210} r="4.5" className="trace-dot"/>}
      <text x="20" y="280" className="axis-label">oldest</text><text x="960" y="280" textAnchor="end" className="axis-label">NOW</text>
    </svg>
    <div className="chart-foot"><span>TRACE SOURCE <b>{points.at(-1)?.source?.includes('ECU PROFILE') ? 'ESP32 ECU PROFILE / USB' : 'ESP32 USB SERIAL'}</b></span><span>LAST FRAME <b>{timeStamp(points.at(-1)?.receivedAt)}</b></span><span>FRAMES <b>{points.length}</b></span></div>
  </div>;
}

function App() {
  const [link, setLink] = useState('disconnected');
  const [data, setData] = useState(EMPTY);
  const [hasFrame, setHasFrame] = useState(false);
  const [frames, setFrames] = useState([]);
  const [events, setEvents] = useState([{ time: new Date(), type: 'SYSTEM', message: 'Workbench initialized. Connect the ESP32 serial device.' }]);
  const [nav, setNav] = useState('Overview');
  const [metric, setMetric] = useState('rpm');
  const [baudRate, setBaudRate] = useState(115200);
  const [rxCount, setRxCount] = useState(0);
  const [lastFault, setLastFault] = useState('');
  const portRef = useRef(null);
  const readerRef = useRef(null);
  const stopRef = useRef(false);

  const addEvent = (type, message) => setEvents(prev => [{ time: new Date(), type, message }, ...prev].slice(0, 100));

  const onFrame = (raw) => {
    const next = normalizeFrame(raw);
    setData(next);
    setHasFrame(true);
    setRxCount(n => n + 1);
    setFrames(prev => [...prev, next].slice(-120));
    const fault = next.fault && next.fault !== 'NONE' ? next.fault : '';
    if (fault !== lastFault) {
      setLastFault(fault);
      if (fault) addEvent('DIAGNOSTIC', `Sensor diagnostic reported: ${fault}`);
      else if (lastFault) addEvent('DIAGNOSTIC', 'Sensor diagnostic returned to normal.');
    }
  };

  const disconnect = async (manual = true) => {
    stopRef.current = true;
    const reader = readerRef.current;
    if (reader) {
      try { await reader.cancel(); } catch { /* device may already be disconnected */ }
    }
    const port = portRef.current;
    if (port) {
      try { await port.close(); } catch { /* already closed */ }
    }
    readerRef.current = null;
    portRef.current = null;
    setLink('disconnected');
    if (manual) addEvent('LINK', 'USB serial port disconnected by user.');
  };

  const connect = async () => {
    if (!('serial' in navigator)) {
      addEvent('BROWSER', 'Web Serial is not available. Open this dashboard in current Chrome or Edge.');
      return;
    }
    try {
      const port = await navigator.serial.requestPort();
      await port.open({ baudRate: Number(baudRate), dataBits: 8, stopBits: 1, parity: 'none' });
      portRef.current = port;
      stopRef.current = false;
      setLink('connected');
      setRxCount(0);
      addEvent('LINK', `USB serial connected at ${baudRate} baud.`);
      const decoder = new TextDecoder();
      let buffer = '';
      while (port.readable && !stopRef.current) {
        const reader = port.readable.getReader();
        readerRef.current = reader;
        try {
          while (!stopRef.current) {
            const { value, done } = await reader.read();
            if (done) break;
            buffer += decoder.decode(value, { stream: true });
            let newline;
            while ((newline = buffer.indexOf('\n')) >= 0) {
              const line = buffer.slice(0, newline).trim();
              buffer = buffer.slice(newline + 1);
              if (!line) continue;
              try { onFrame(JSON.parse(line)); }
              catch { addEvent('SERIAL', 'A non-JSON serial line was ignored.'); }
            }
          }
        } finally {
          reader.releaseLock();
          readerRef.current = null;
        }
      }
      if (!stopRef.current) {
        try { await port.close(); } catch { /* ignored */ }
        portRef.current = null;
        setLink('disconnected');
        addEvent('LINK', 'USB serial stream ended.');
      }
    } catch (err) {
      if (err?.name === 'NotFoundError') return;
      addEvent('LINK', `Could not open USB serial port: ${err?.message || err}`);
      setLink('disconnected');
    }
  };

  useEffect(() => {
    const onDisconnect = (event) => {
      if (portRef.current && event.target === portRef.current) {
        portRef.current = null;
        readerRef.current = null;
        stopRef.current = true;
        setLink('disconnected');
        addEvent('LINK', 'USB device was physically disconnected.');
      }
    };
    navigator.serial?.addEventListener?.('disconnect', onDisconnect);
    return () => navigator.serial?.removeEventListener?.('disconnect', onDisconnect);
  }, []);

  useEffect(() => () => { stopRef.current = true; }, []);

  const stateClass = (value) => {
    const s = String(value || '').toLowerCase();
    if (s.includes('overheat') || s.includes('fault') || s.includes('fail')) return 'state-warn';
    if (s.includes('cool')) return 'state-cool';
    if (s.includes('normal') || s.includes('running') || s === 'off') return 'state-ok';
    return 'state-neutral';
  };

  const diagnostics = useMemo(() => {
    const out = [];
    if (data.fault && data.fault !== 'NONE') out.push(data.fault);
    if (data.tempC === null) out.push('DS18B20 temperature value unavailable');
    if (data.fanVoltage === null || data.fanCurrentA === null) out.push('INA219 measurement unavailable');
    if (!out.length && hasFrame) out.push('No active sensor diagnostics reported');
    if (!hasFrame) out.push('Waiting for the first valid telemetry frame');
    return out;
  }, [data, hasFrame]);

  return <div className="app-shell">
    <header className="topbar">
      <div className="top-cell target-cell"><span className="top-label">ECU TARGET PROFILE</span><strong>QNX SDP 8.0 · x86_64</strong></div>
      <div className="top-cell"><span className="top-label">BUS / TRANSPORT</span><strong>USB SERIAL / JSON</strong></div>
      <div className="top-cell"><span className="top-label">BAUD RATE</span><strong>{baudRate.toLocaleString('en-US')}</strong></div>
      <div className="top-cell link-cell"><span className={`status-dot ${link === 'connected' ? 'green' : 'gray'}`}/><span className="top-label">LINK</span><strong className={link === 'connected' ? 'green-text' : 'muted'}>{link === 'connected' ? 'CONNECTED' : 'DISCONNECTED'}</strong></div>
      <div className="top-cell"><span className="top-label">TELEMETRY</span><strong>{hasFrame ? 'RECEIVING' : 'WAITING FOR DATA'}</strong></div>
      <div className="top-actions">{link === 'connected' ? <button className="btn btn-outline" onClick={() => disconnect(true)}>DISCONNECT USB</button> : <button className="btn btn-green" onClick={connect}><Icon type="plug"/> CONNECT USB</button>}</div>
    </header>

    <div className="layout">
      <aside className="sidebar">
        <div className="brand"><div className="brand-kicker">ECU / 01</div><div className="brand-name">MINI AUTOMATED ECU</div><div className="brand-sub">CALIBRATION WORKBENCH</div></div>
        <div className="side-heading">WORKSPACE</div>
        <nav>{NAV.map(([name, no], i) => <button key={name} className={`nav-item ${nav === name ? 'active' : ''}`} onClick={() => setNav(name)}><span className="nav-no">{no}</span><Icon type={['grid','pulse','fan','shield','list','sliders'][i]}/><span>{name}</span></button>)}</nav>
        <div className="sidebar-bottom"><div className="side-foot-label">TARGET PROFILE</div><strong>QNX SDP 8.0</strong><span>x86_64 integration profile</span></div>
      </aside>

      <main className="main-content">
        <div className="page-heading"><div><div className="breadcrumb">ECU CALIBRATION / CONTROL UNIT 01</div><h1>{nav === 'Overview' ? 'Mini automated ECU' : nav}</h1><p>Measurement, actuator feedback and fault-response verification.</p></div><div className="session-box"><div><span className="top-label">SESSION</span><strong>ECU-01 / USB TRACE</strong></div><div><span className="top-label">OPERATING STATE</span><strong className={`pill ${stateClass(data.ecuState)}`}>{hasFrame ? data.ecuState : 'STANDBY'}</strong></div></div></div>

        <div className="dashboard-grid">
          <section className="panel trace-panel">
            <div className="metric-tabs">{[['rpm','ENGINE SPEED'],['tempC','ENGINE SURFACE TEMPERATURE'],['fanCurrentA','FAN BRANCH CURRENT']].map(([key,label]) => <button key={key} className={metric === key ? 'selected' : ''} onClick={() => setMetric(key)}>{label}</button>)}</div>
            <Chart points={frames} metric={metric}/>
          </section>

          <section className="panel readout-panel">
            <div className="panel-header"><h2>SIGNAL READOUT</h2><span className="muted tiny">7 CHANNELS</span></div>
            <div className="readout-list">
              <Readout label="Engine speed" value={fmt(data.rpm,0)} unit="rpm"/>
              <Readout label="Surface temperature" value={fmt(data.tempC,1)} unit="degC"/>
              <Readout label="Fan command" value={fmt(data.fanPwm,0)} unit="%"/>
              <Readout label="Fan voltage" value={fmt(data.fanVoltage,2)} unit="V"/>
              <Readout label="Fan current" value={fmt(data.fanCurrentA,3)} unit="A"/>
              <Readout label="Fan power" value={fmt(data.fanPowerW,2)} unit="W"/>
              <Readout label="RPM target" value={fmt(data.rpmTarget,0)} unit="rpm"/>
            </div>
            <div className="readout-status"><div><span>ECU STATE</span><b className={stateClass(data.ecuState)}>{hasFrame ? data.ecuState : 'WAITING'}</b></div><div><span>CONTROL MODE</span><b>{data.mode}</b></div><div><span>IGNITION</span><b className={data.ignition ? 'green-text' : 'muted'}>{data.ignition ? 'ON' : 'OFF'}</b></div><div><span>COOLING FAN</span><b className={data.fan ? 'green-text' : 'muted'}>{data.fan ? 'ON' : 'OFF'}</b></div></div>
          </section>

          <section className="panel lower-panel diagnostics-panel">
            <div className="panel-header"><h2>DIAGNOSTICS / SENSOR HEALTH</h2><span className={`pill ${diagnostics.some(d => !d.includes('No active')) && hasFrame ? 'state-warn' : 'state-ok'}`}>{hasFrame ? (diagnostics.some(d => !d.includes('No active')) ? 'CHECK INPUTS' : 'NOMINAL') : 'AWAITING DATA'}</span></div>
            {diagnostics.map((item, i) => <div className="diagnostic-row" key={i}><span className="diag-marker"/>{item}</div>)}
            <div className="diagnostic-note">USB link state is based on the browser serial port. Sensor diagnostics are shown separately and do not change the USB connection indicator.</div>
          </section>

          <section className="panel lower-panel config-panel">
            <div className="panel-header"><h2>INTERFACE / SESSION</h2><span className="muted tiny">LIVE</span></div>
            <div className="config-row"><span>Physical interface</span><b>USB serial · CP210x / ESP32</b></div>
            <div className="config-row"><span>Serial baud rate</span><b>{baudRate.toLocaleString('en-US')} bps</b></div>
            <div className="config-row"><span>Received frames</span><b>{rxCount}</b></div>
            <div className="config-row"><span>Last valid frame</span><b>{timeStamp(data.receivedAt)}</b></div>
            <div className="config-row"><span>Telemetry source</span><b>{hasFrame ? data.source : 'Not detected'}</b></div>
            <p className="config-help">Connect the ESP32 using Chrome or Edge. Close Arduino Serial Monitor before opening the USB port here.</p>
          </section>

          <section className="panel event-panel">
            <div className="panel-header"><h2>ECU / TEST-CASE EVENT LOG</h2><span className="muted tiny">{events.length} EVENTS</span></div>
            <div className="event-table"><div className="event-head"><span>TIME</span><span>TYPE</span><span>EVENT</span></div>{events.slice(0,8).map((e,i)=><div className="event-row" key={`${e.time.getTime()}-${i}`}><span>{timeStamp(e.time)}</span><span className="event-type">{e.type}</span><span>{e.message}</span></div>)}</div>
          </section>
        </div>
        <footer className="footer"><span>MINI AUTOMOTIVE ECU · CALIBRATION WORKBENCH</span><span>UI PROFILE: QNX SDP 8.0 / x86_64 · TELEMETRY INPUT: ESP32 USB SERIAL</span></footer>
      </main>
    </div>
  </div>;
}

function Readout({ label, value, unit }) {
  return <div className="readout-row"><span>{label}</span><strong>{value}</strong><small>{unit}</small></div>;
}

createRoot(document.getElementById('root')).render(<App/>);
