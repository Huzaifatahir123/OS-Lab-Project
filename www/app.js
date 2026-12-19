/*
 * MWS Control Room — live M1 telemetry client.
 * M1 values come from GET /api/metrics. CGI, cache and security values remain
 * unavailable until M2/M3 publish their own telemetry endpoints.
 */
(() => {
  'use strict';

  const $ = (selector, root = document) => root.querySelector(selector);
  const $$ = (selector, root = document) => Array.from(root.querySelectorAll(selector));
  const pad = (value) => String(value).padStart(2, '0');
  const state = {
    connected: false,
    requestsPerSec: null,
    totalRequests: null,
    previousTotal: null,
    previousSampleAt: 0,
    connections: null,
    queue: null,
    queueCapacity: 128,
    latency: null,
    workersOnline: 0,
    workersBusy: 0,
    scheduler: 'FIFO',
    workers: [],
    chartValues: [],
    range: 60,
    cache: null,
    cgi: null,
    maxRequestsPreview: 30,
    lockdownPreview: false
  };

  const setText = (id, value) => {
    const node = document.getElementById(id);
    if (node) node.textContent = String(value);
  };
  const setWidth = (id, percent) => {
    const node = document.getElementById(id);
    if (node) node.style.width = `${Math.max(0, Math.min(100, percent))}%`;
  };

  function toast(message) {
    const node = $('#toast');
    if (!node) return;
    node.textContent = message;
    node.classList.add('show');
    window.clearTimeout(toast.timer);
    toast.timer = window.setTimeout(() => node.classList.remove('show'), 3200);
  }

  function updateClock() {
    const now = new Date();
    setText('clock', `${pad(now.getHours())}:${pad(now.getMinutes())}:${pad(now.getSeconds())}`);
    const uptime = Number(window.MWS_METRICS?.uptimeSeconds);
    if (Number.isFinite(uptime)) {
      const seconds = Math.floor(uptime);
      setText('uptime', `${pad(Math.floor(seconds / 3600))}:${pad(Math.floor(seconds / 60) % 60)}:${pad(seconds % 60)}`);
    }
  }

  function drawBars(container, values, className) {
    if (!container) return;
    const fragment = document.createDocumentFragment();
    values.forEach((value) => {
      const bar = document.createElement('span');
      bar.className = className || '';
      const height = state.connected ? Math.max(5, Math.min(100, Number(value) || 0)) : 5;
      bar.style.setProperty('--bar-height', `${height}%`);
      fragment.appendChild(bar);
    });
    container.replaceChildren(fragment);
  }

  function drawChart() {
    const values = state.chartValues;
    if (!values.length) {
      ['chartLine', 'chartArea'].forEach((id) => {
        const node = document.getElementById(id);
        if (node) node.setAttribute('d', 'M0 220 L900 220');
      });
      setText('peakRate', '—');
      setText('averageRate', '—');
      setText('sampleCount', '0');
      return;
    }

    const width = 900;
    const height = 220;
    const maxValue = Math.max(10, Math.ceil(Math.max(...values) / 10) * 10);
    const xStep = values.length > 1 ? width / (values.length - 1) : width;
    const points = values.map((value, index) => ({
      x: index * xStep,
      y: height - (Math.max(0, Number(value) || 0) / maxValue) * height
    }));
    const path = points.map((point, index) => `${index === 0 ? 'M' : 'L'}${point.x.toFixed(1)} ${point.y.toFixed(1)}`).join(' ');
    const line = $('#chartLine');
    const area = $('#chartArea');
    const marker = $('#chartPoint');
    if (line) line.setAttribute('d', path);
    if (area) area.setAttribute('d', `${path} L${width} ${height} L0 ${height} Z`);
    if (marker) {
      const last = points[points.length - 1];
      marker.setAttribute('cx', last.x.toFixed(1));
      marker.setAttribute('cy', last.y.toFixed(1));
    }
    [maxValue, maxValue * 0.75, maxValue * 0.5, maxValue * 0.25, 0].forEach((value, index) => {
      setText(`chartAxis${index}`, Math.round(value));
    });
    setText('peakRate', Math.max(...values).toFixed(1));
    setText('averageRate', (values.reduce((sum, value) => sum + value, 0) / values.length).toFixed(1));
    setText('sampleCount', values.length);

    const labels = [state.range, state.range * 0.75, state.range * 0.5, state.range * 0.25];
    labels.forEach((seconds, index) => {
      const value = Math.round(seconds);
      const label = document.getElementById(`chartLabel${index}`);
      if (!label) return;
      label.textContent = value < 60 ? `−${value}s` : `−${Math.floor(value / 60)}:${pad(value % 60)}`;
    });
  }

  function renderWorkers() {
    const list = $('#workerList');
    if (!list) return;
    if (!state.connected || !state.workers.length) {
      list.innerHTML = '<p class="telemetry-empty">Waiting for live worker telemetry from M1.</p>';
      return;
    }
    const fragment = document.createDocumentFragment();
    state.workers.forEach((worker, index) => {
      const row = document.createElement('div');
      row.className = 'worker-row';
      const name = document.createElement('span');
      name.className = 'worker-name';
      name.textContent = String(worker.name || `WK-${pad(index + 1)}`);
      const status = document.createElement('span');
      status.className = `worker-state ${worker.busy ? 'busy' : 'idle'}`;
      status.textContent = worker.busy ? 'BUSY' : 'IDLE';
      const track = document.createElement('span');
      track.className = 'worker-bar';
      const fill = document.createElement('i');
      const utilization = Math.max(0, Math.min(100, Number(worker.utilization) || 0));
      fill.style.width = `${utilization}%`;
      track.appendChild(fill);
      const amount = document.createElement('strong');
      amount.textContent = `${utilization}%`;
      row.append(name, status, track, amount);
      fragment.appendChild(row);
    });
    list.replaceChildren(fragment);
  }

  function renderMetrics() {
    if (!state.connected) {
      ['requestsPerSec', 'activeConnections', 'queueDepth', 'avgLatency', 'nodeLoad', 'queuePercent', 'connectionPercent'].forEach((id) => setText(id, '—'));
      setText('workersOnline', '—');
      setWidth('connectionTrack', 0);
      setWidth('queueTrack', 0);
      setWidth('nodeLoadTrack', 0);
      drawBars($('#requestSpark'), [], '');
      drawBars($('#latencyBars'), [], '');
      drawChart();
      renderWorkers();
      return;
    }

    setText('requestsPerSec', state.requestsPerSec.toFixed(1));
    setText('activeConnections', state.connections);
    setText('queueDepth', state.queue);
    setText('avgLatency', state.latency.toFixed(2));
    setText('queuePercent', `${Math.round((state.queue / state.queueCapacity) * 100)}%`);
    setText('connectionPercent', 'LIVE');
    setWidth('connectionTrack', Math.min(100, (state.connections / 32) * 100));
    setWidth('queueTrack', (state.queue / state.queueCapacity) * 100);
    const busyPercent = state.workersOnline > 0 ? (state.workersBusy / state.workersOnline) * 100 : 0;
    setText('nodeLoad', `${Math.round(busyPercent)}%`);
    setWidth('nodeLoadTrack', busyPercent);
    setText('workersOnline', `${state.workersOnline} / ${state.workersOnline}`);
    setText('schedulerLabel', state.scheduler);
    drawBars($('#requestSpark'), state.chartValues.slice(-12), '');
    drawBars($('#latencyBars'), state.chartValues.slice(-10).map((value) => Math.min(100, value * 2)), '');
    drawChart();
    renderWorkers();
  }

  function renderCache() {
    const cache = state.cache;
    if (!cache) {
      setText('hitRatio', '—');
      setText('cacheHits', '—');
      setText('cacheMisses', '—');
      setText('evictions', '—');
      setText('memoryUsed', '—');
      const donut = $('#cacheDonut');
      if (donut) donut.style.background = 'conic-gradient(#303a40 0 100%)';
      setWidth('memoryTrack', 0);
      return;
    }
    const ratio = Math.max(0, Math.min(100, Number(cache.hitRatio) || 0));
    setText('hitRatio', `${ratio.toFixed(1)}%`);
    setText('cacheHits', Number(cache.hits || 0).toLocaleString());
    setText('cacheMisses', Number(cache.misses || 0).toLocaleString());
    setText('evictions', Number(cache.evictions || 0).toLocaleString());
    setText('memoryUsed', Number(cache.memoryUsedMb || 0).toFixed(1));
    const donut = $('#cacheDonut');
    if (donut) donut.style.background = `conic-gradient(var(--ice) 0 ${ratio}%, #303a40 ${ratio}% 100%)`;
    setWidth('memoryTrack', (Number(cache.memoryUsedMb || 0) / Number(cache.capacityMb || 64)) * 100);
  }

  function setConnectionStatus(kind, message) {
    const badge = $('.demo-badge');
    const note = $('#connectionNote');
    if (badge) {
      badge.classList.toggle('live-badge', kind === 'live');
      badge.innerHTML = `<span></span> ${kind === 'live' ? 'M1 LIVE' : kind === 'offline' ? 'SERVER OFFLINE' : 'CONNECTING'}`;
    }
    if (note) note.innerHTML = `<span class="status-light"></span> ${message}`;
  }

  function statusClass(status) {
    const value = String(status).toUpperCase();
    if (value.includes('429') || value.includes('BLOCK') || value.includes('DENIED')) return 'warning';
    if (value.includes('QUEUE') || value.includes('DISPATCH') || value.includes('EVICT')) return 'info';
    return 'success';
  }

  function addEvent(moduleName, eventName, detail, result = 'OK') {
    const body = $('#eventRows');
    if (!body) return;
    const placeholder = $('.empty-events', body);
    if (placeholder) placeholder.remove();
    const now = new Date();
    const row = document.createElement('tr');
    const values = [`${pad(now.getHours())}:${pad(now.getMinutes())}:${pad(now.getSeconds())}`, moduleName, eventName, detail, result];
    values.forEach((value, index) => {
      const cell = document.createElement('td');
      if (index === 1) {
        const chip = document.createElement('span');
        const map = { M1: 'm1-chip', M2: 'm2-chip', M3: 'm3-chip', SH: 'sh-chip' };
        chip.className = `module-chip ${map[moduleName] || 'm1-chip'}`;
        chip.textContent = value;
        cell.appendChild(chip);
      } else if (index === 4) {
        const pill = document.createElement('span');
        pill.className = `result-pill ${statusClass(result)}`;
        pill.textContent = value;
        cell.appendChild(pill);
      } else cell.textContent = value;
      row.appendChild(cell);
    });
    body.prepend(row);
    while (body.children.length > 30) body.lastElementChild.remove();
    filterEvents();
  }

  function filterEvents() {
    const query = ($('#eventSearch')?.value || '').trim().toLowerCase();
    let visible = 0;
    $$('#eventRows tr').forEach((row) => {
      const match = !query || row.textContent.toLowerCase().includes(query);
      row.hidden = !match;
      if (match && !row.classList.contains('empty-events')) visible++;
    });
    setText('eventCount', pad(visible));
  }

  let lastSampleTotal = null;
  let lastSampleTime = 0;

  function updateMetrics(payload) {
    if (!payload || payload.source !== 'm1') throw new Error('Unexpected metrics response');
    const now = performance.now();
    const total = Number(payload.requestsTotal);
    if (Number.isFinite(total)) {
      if (lastSampleTotal !== null && lastSampleTime > 0 && now > lastSampleTime) {
        const elapsedSeconds = (now - lastSampleTime) / 1000;
        const delta = Math.max(0, total - lastSampleTotal);
        state.requestsPerSec = delta / elapsedSeconds;
        state.chartValues.push(state.requestsPerSec);
        if (state.chartValues.length > state.range) state.chartValues.shift();
      } else {
        state.requestsPerSec = 0;
        state.chartValues.push(0);
      }
      lastSampleTotal = total;
      lastSampleTime = now;
      state.totalRequests = total;
    }

    state.connections = Math.max(0, Number(payload.activeConnections) || 0);
    state.queue = Math.max(0, Number(payload.queueDepth) || 0);
    state.queueCapacity = Math.max(1, Number(payload.queueCapacity) || 128);
    state.latency = Math.max(0, Number(payload.avgLatencyMs) || 0);
    if (payload.acceptor && typeof payload.acceptor === 'object') {
      state.workersOnline = Math.max(0, Number(payload.acceptor.workersOnline) || 0);
      state.workersBusy = Math.max(0, Number(payload.acceptor.workersBusy) || 0);
      state.scheduler = String(payload.acceptor.scheduler || 'UNKNOWN').toUpperCase();
      $$('[data-scheduler]').forEach((button) => {
        const active = button.dataset.scheduler.toUpperCase() === state.scheduler;
        button.classList.toggle('active', active);
        button.setAttribute('aria-pressed', String(active));
      });
      state.workers = Array.isArray(payload.acceptor.workers) ? payload.acceptor.workers : [];
    }
    window.MWS_METRICS = payload;
    state.connected = true;
    setConnectionStatus('live', 'M1 LIVE · M2 / M3 TELEMETRY NOT CONNECTED');
    setText('snapshotStatus', 'M1 live · M2 / M3 pending');
    setText('snapshotM1', 'ONLINE');
    setWidth('snapshotM1Bar', 100);
    renderMetrics();
    updateClock();
  }

  async function pollMetrics() {
    try {
      const response = await fetch(`/api/metrics?_=${Date.now()}`, {
        method: 'GET',
        cache: 'no-store',
        headers: { Accept: 'application/json' }
      });
      if (!response.ok) throw new Error(`Metrics endpoint returned HTTP ${response.status}`);
      const payload = await response.json();
      updateMetrics(payload);
    } catch (error) {
      if (!state.connected) {
        setConnectionStatus('offline', 'M1 METRICS ENDPOINT UNAVAILABLE');
        setText('snapshotStatus', 'M1 telemetry unavailable');
        setText('snapshotM1', 'OFFLINE');
        setWidth('snapshotM1Bar', 0);
        renderMetrics();
      } else {
        setConnectionStatus('offline', 'TELEMETRY CONNECTION LOST · LAST VALUES SHOWN');
        setText('snapshotStatus', 'M1 connection lost · last values shown');
      }
      console.warn('MWS metrics polling failed:', error.message);
    }
  }

  function setPressed(buttons, selected) {
    buttons.forEach((button) => {
      const active = button === selected;
      button.classList.toggle('active', active);
      button.setAttribute('aria-pressed', String(active));
    });
  }

  const navLinks = $$('[data-nav]');
  const navSections = navLinks.map((link) => document.getElementById(link.dataset.nav)).filter(Boolean);
  if ('IntersectionObserver' in window) {
    const observer = new IntersectionObserver((entries) => {
      entries.forEach((entry) => {
        if (!entry.isIntersecting) return;
        navLinks.forEach((link) => link.classList.toggle('active', link.dataset.nav === entry.target.id));
      });
    }, { rootMargin: '-20% 0px -65% 0px', threshold: 0 });
    navSections.forEach((section) => observer.observe(section));
  }

  // These selectors remain preview controls until the matching backend command APIs are added.
  const schedulerButtons = $$('[data-scheduler]');
  schedulerButtons.forEach((button) => button.addEventListener('click', () => {
    toast('Preview only: restart M1 with --scheduler fifo or --scheduler srpt to change the actual policy.');
  }));
  const cgiButtons = $$('[data-cgi-mode]');
  cgiButtons.forEach((button) => button.addEventListener('click', () => {
    toast('Preview only: CGI process mode is selected when the CGI service is started.');
  }));
  const cacheButtons = $$('[data-cache-policy]');
  cacheButtons.forEach((button) => button.addEventListener('click', () => {
    toast('Preview only: the live cache policy must be configured through M3.');
  }));

  $('#rateLimitSlider')?.addEventListener('input', (event) => {
    state.maxRequestsPreview = Number(event.target.value);
    setText('rateLimitValue', state.maxRequestsPreview);
  });
  $('#rateLimitSlider')?.addEventListener('change', () => toast('Preview only: this slider does not yet update the shared-memory token bucket.'));
  $('#lockdownToggle')?.addEventListener('click', (event) => {
    state.lockdownPreview = !state.lockdownPreview;
    event.currentTarget.setAttribute('aria-checked', String(state.lockdownPreview));
    $('#shield')?.classList.toggle('lockdown', state.lockdownPreview);
    setText('shieldState', state.lockdownPreview ? 'LOCKDOWN PREVIEW' : 'GUARD PREVIEW');
    toast('Preview only: emergency lockdown is not connected to the shared-memory rate limiter.');
  });
  $('#ipTable')?.addEventListener('click', (event) => {
    const button = event.target.closest('[data-unban]');
    if (!button) return;
    toast('IP unban is not connected to the shared-memory blacklist yet.');
  });
  $('#flushCache')?.addEventListener('click', () => toast('Cache flush is not connected to the M3 service yet.'));
  $('#eventSearch')?.addEventListener('input', filterEvents);
  $('#clearEvents')?.addEventListener('click', () => {
    const body = $('#eventRows');
    if (body) body.replaceChildren();
    setText('eventCount', '00');
    toast('Local event view cleared. Backend logs are not affected.');
  });

  const rangeButtons = $$('[data-range]');
  rangeButtons.forEach((button) => button.addEventListener('click', () => {
    state.range = Number(button.dataset.range);
    setPressed(rangeButtons, button);
    while (state.chartValues.length > state.range) state.chartValues.shift();
    drawChart();
  }));

  const dialog = $('#infoDialog');
  $('#helpButton')?.addEventListener('click', () => dialog?.showModal?.());
  $('#closeHelp')?.addEventListener('click', () => dialog?.close());
  dialog?.addEventListener('click', (event) => { if (event.target === dialog) dialog.close(); });

  window.MWSDashboard = {
    updateMetrics,
    addEvent,
    updateCacheMetrics(cache) { state.cache = cache; renderCache(); },
    updateCgiMetrics(cgi) { state.cgi = cgi; },
    setDemoValues() { toast('Demo values are disabled. The dashboard only displays metrics received from the backend.'); }
  };

  // Initial state is deliberately blank: no fabricated counters or event samples.
  setConnectionStatus('connecting', 'CONNECTING TO M1 METRICS API');
  renderMetrics();
  renderCache();
  filterEvents();
  updateClock();
  pollMetrics();
  window.setInterval(pollMetrics, 1000);
  window.setInterval(updateClock, 1000);
})();
