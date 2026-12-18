/*
 * MWS Control Room — front-end preview.
 * All initial values and controls are simulated locally. They do not yet
 * read from or modify the Linux server, CGI process manager or cache service.
 * A backend bridge can call window.MWSDashboard.updateMetrics(payload).
 */
(() => {
  'use strict';

  const $ = (selector, root = document) => root.querySelector(selector);
  const $$ = (selector, root = document) => Array.from(root.querySelectorAll(selector));
  const startedAt = Date.now();
  const state = {
    tick: 0,
    requests: 128,
    connections: 24,
    queue: 17,
    latency: 42,
    hitRatio: 78,
    hits: 8412,
    misses: 2368,
    evictions: 146,
    memory: 42.7,
    maxRequests: 30,
    lockdown: false,
    scheduler: 'fifo',
    cgiMode: 'ondemand',
    cachePolicy: 'lru',
    range: 60,
    chartValues: [92, 104, 98, 116, 109, 132, 121, 145, 133, 151, 139, 164, 148, 171, 156, 178, 163, 128],
    eventCount: 5,
    liveConnected: false
  };

  const pad = (value) => String(value).padStart(2, '0');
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
    toast.timer = window.setTimeout(() => node.classList.remove('show'), 3400);
  }

  function updateClock() {
    const now = new Date();
    setText('clock', `${pad(now.getHours())}:${pad(now.getMinutes())}:${pad(now.getSeconds())}`);
    const elapsed = Math.floor((Date.now() - startedAt) / 1000);
    setText('uptime', `${pad(Math.floor(elapsed / 3600))}:${pad(Math.floor(elapsed / 60) % 60)}:${pad(elapsed % 60)}`);
  }

  function drawBars(container, values, className) {
    if (!container) return;
    const fragment = document.createDocumentFragment();
    values.forEach((value) => {
      const bar = document.createElement('span');
      bar.className = className || '';
      bar.style.setProperty('--bar-height', `${Math.max(8, Math.min(100, value))}%`);
      fragment.appendChild(bar);
    });
    container.replaceChildren(fragment);
  }

  function drawChart() {
    const values = state.chartValues;
    if (!values.length) return;
    const width = 900;
    const height = 220;
    const maxValue = 200;
    const xStep = values.length > 1 ? width / (values.length - 1) : width;
    const points = values.map((value, index) => {
      const x = index * xStep;
      const y = height - (Math.max(0, Math.min(maxValue, value)) / maxValue) * height;
      return { x, y };
    });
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
    setText('peakRate', Math.max(...values));
    setText('averageRate', Math.round(values.reduce((sum, value) => sum + value, 0) / values.length));
    setText('sampleCount', values.length);
    const labels = [state.range, state.range * 0.75, state.range * 0.5, state.range * 0.25];
    labels.forEach((seconds, index) => {
      const label = document.getElementById(`chartLabel${index}`);
      if (!label) return;
      const value = Math.round(seconds);
      label.textContent = value < 60 ? `−${value}s` : `−${Math.floor(value / 60)}:${pad(value % 60)}`;
    });
  }

  function renderMetrics() {
    setText('requestsPerSec', state.requests);
    setText('activeConnections', state.connections);
    setText('queueDepth', state.queue);
    setText('avgLatency', state.latency);
    setText('queuePercent', `${Math.round((state.queue / 128) * 100)}%`);
    setText('connectionPercent', `${Math.round((state.connections / 500) * 100)}%`);
    setWidth('connectionTrack', (state.connections / 500) * 100);
    setWidth('queueTrack', (state.queue / 128) * 100);
    const load = Math.min(96, 18 + Math.round((state.queue / 128) * 42 + (state.connections / 500) * 36));
    setText('nodeLoad', `${load}%`);
    setWidth('nodeLoadTrack', load);
    drawBars($('#requestSpark'), state.chartValues.slice(-12), '');
    drawBars($('#latencyBars'), state.chartValues.slice(-10).map((value) => 100 - value / 2), '');
    drawChart();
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
    const now = new Date();
    const row = document.createElement('tr');
    const values = [
      `${pad(now.getHours())}:${pad(now.getMinutes())}:${pad(now.getSeconds())}`,
      moduleName,
      eventName,
      detail,
      result
    ];
    values.forEach((value, index) => {
      const cell = document.createElement('td');
      if (index === 1) {
        const chip = document.createElement('span');
        const chipMap = { M1: 'm1-chip', M2: 'm2-chip', M3: 'm3-chip', SH: 'sh-chip' };
        chip.className = `module-chip ${chipMap[moduleName] || 'm1-chip'}`;
        chip.textContent = value;
        cell.appendChild(chip);
      } else if (index === 4) {
        const pill = document.createElement('span');
        pill.className = `result-pill ${statusClass(result)}`;
        pill.textContent = value;
        cell.appendChild(pill);
      } else {
        cell.textContent = value;
      }
      row.appendChild(cell);
    });
    body.prepend(row);
    while (body.children.length > 20) body.lastElementChild.remove();
    state.eventCount = body.children.length;
    setText('eventCount', pad(state.eventCount));
    filterEvents();
  }

  function filterEvents() {
    const query = ($('#eventSearch')?.value || '').trim().toLowerCase();
    const rows = $$('#eventRows tr');
    let visible = 0;
    rows.forEach((row) => {
      const match = !query || row.textContent.toLowerCase().includes(query);
      row.hidden = !match;
      if (match) visible += 1;
    });
    setText('eventCount', pad(visible));
  }

  function renderCache() {
    const safeRatio = Math.max(0, Math.min(100, state.hitRatio));
    setText('hitRatio', `${safeRatio}%`);
    setText('cacheHits', state.hits.toLocaleString());
    setText('cacheMisses', state.misses.toLocaleString());
    setText('evictions', state.evictions.toLocaleString());
    setText('memoryUsed', state.memory.toFixed(1));
    const donut = $('#cacheDonut');
    if (donut) {
      donut.style.background = `conic-gradient(var(--ice) 0 ${safeRatio}%, #303a40 ${safeRatio}% 100%)`;
      donut.setAttribute('aria-label', `Cache hit ratio ${safeRatio} percent`);
    }
    setWidth('memoryTrack', (state.memory / 64) * 100);
  }

  function demoTick() {
    if (state.liveConnected) return;
    state.tick += 1;
    state.requests = Math.max(22, Math.min(198, state.requests + Math.round((Math.random() - 0.49) * 15)));
    state.connections = Math.max(0, Math.min(120, state.connections + Math.round((Math.random() - 0.5) * 5)));
    state.queue = Math.max(0, Math.min(128, state.queue + Math.round((Math.random() - 0.55) * 8)));
    state.latency = Math.max(12, Math.min(160, state.latency + Math.round((Math.random() - 0.52) * 7)));
    state.chartValues.push(state.requests);
    const maxPoints = state.range === 60 ? 18 : state.range === 300 ? 28 : 40;
    if (state.chartValues.length > maxPoints) state.chartValues.shift();
    renderMetrics();

    if (state.tick % 4 === 0) {
      const samples = [
        ['M1', 'REQUEST_ACCEPTED', 'GET /index.html · 127.0.0.1', '200 OK'],
        ['M2', 'CGI_COMPLETED', '/cgi-bin/report.py · 184 ms', '200 OK'],
        ['M3', 'CACHE_HIT', '/style.css · 12.4 KB', 'SERVED'],
        ['M1', 'QUEUE_DISPATCH', `request_id=${10482 + state.tick} · worker=WK-0${1 + (state.tick % 4)}`, 'DISPATCHED'],
        ['SH', 'RATE_CHECK', '127.0.0.1 · token bucket', 'ALLOWED']
      ];
      addEvent(...samples[Math.floor(Math.random() * samples.length)]);
    }
  }

  function setPressed(buttons, selected) {
    buttons.forEach((button) => {
      const active = button === selected;
      button.classList.toggle('active', active);
      button.setAttribute('aria-pressed', String(active));
    });
  }

  // Scroll position updates the active navigation link.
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

  // All controls below are demo-only until connected to real backend endpoints.
  const schedulerButtons = $$('[data-scheduler]');
  schedulerButtons.forEach((button) => button.addEventListener('click', () => {
    state.scheduler = button.dataset.scheduler;
    setPressed(schedulerButtons, button);
    setText('schedulerLabel', state.scheduler.toUpperCase());
    addEvent('M1', 'SCHEDULER_CHANGED', `policy=${state.scheduler.toUpperCase()}`, 'PREVIEW');
    toast(`Preview only: scheduler set to ${state.scheduler.toUpperCase()}. The C server is not changed.`);
  }));

  const cgiButtons = $$('[data-cgi-mode]');
  cgiButtons.forEach((button) => button.addEventListener('click', () => {
    state.cgiMode = button.dataset.cgiMode;
    setPressed(cgiButtons, button);
    $$('.choice-card i').forEach((icon) => { icon.textContent = icon.closest('button') === button ? '✓' : '○'; });
    const label = state.cgiMode === 'prefork' ? 'PRE-FORKED WARM POOL' : 'FORK-ON-DEMAND';
    addEvent('M2', 'PROCESS_STRATEGY', `mode=${label}`, 'PREVIEW');
    toast(`Preview only: CGI strategy changed to ${label}. M2 is not controlled by this button.`);
  }));

  const cacheButtons = $$('[data-cache-policy]');
  cacheButtons.forEach((button) => button.addEventListener('click', () => {
    state.cachePolicy = button.dataset.cachePolicy;
    setPressed(cacheButtons, button);
    addEvent('M3', 'EVICTION_POLICY', `policy=${state.cachePolicy.toUpperCase()}`, 'PREVIEW');
    toast(`Preview only: cache policy set to ${state.cachePolicy.toUpperCase()}. M3 is not changed.`);
  }));

  $('#rateLimitSlider')?.addEventListener('input', (event) => {
    state.maxRequests = Number(event.target.value);
    setText('rateLimitValue', state.maxRequests);
  });
  $('#rateLimitSlider')?.addEventListener('change', () => {
    addEvent('SH', 'RATE_LIMIT_UPDATED', `max_requests_per_sec=${state.maxRequests}`, 'PREVIEW');
    toast(`Preview only: displayed limit set to ${state.maxRequests} requests per second.`);
  });

  $('#lockdownToggle')?.addEventListener('click', (event) => {
    state.lockdown = !state.lockdown;
    event.currentTarget.setAttribute('aria-checked', String(state.lockdown));
    $('#shield')?.classList.toggle('lockdown', state.lockdown);
    setText('shieldState', state.lockdown ? 'LOCKDOWN PREVIEW' : 'GUARD ACTIVE');
    setText('snapshotShield', state.lockdown ? 'LOCKDOWN' : 'ACTIVE');
    setWidth('shieldTrack', state.lockdown ? 100 : 92);
    addEvent('SH', state.lockdown ? 'EMERGENCY_LOCKDOWN' : 'LOCKDOWN_RELEASED', 'operator action · local preview', state.lockdown ? 'PREVIEW ON' : 'PREVIEW OFF');
    toast(state.lockdown ? 'Lockdown preview enabled. No live traffic has been blocked.' : 'Lockdown preview released. No live server setting was changed.');
  });

  $('#ipTable')?.addEventListener('click', (event) => {
    const button = event.target.closest('[data-unban]');
    if (!button) return;
    const row = button.closest('.ip-row');
    const ip = row?.querySelector('code')?.textContent || 'unknown IP';
    row?.remove();
    const count = $$('#ipTable .ip-row').length;
    setText('bannedCount', `${pad(count)} ENTRIES`);
    addEvent('SH', 'IP_REMOVE_PREVIEW', `${ip} · removed from sample list`, 'PREVIEW');
    toast(`${ip} removed from the sample list only. The shared-memory blacklist is unchanged.`);
  });

  $('#flushCache')?.addEventListener('click', () => {
    addEvent('M3', 'CACHE_FLUSH_REQUESTED', 'manual snapshot flush · local preview', 'QUEUED');
    toast('Preview only: flush request recorded in the event log. The cache service was not signalled.');
  });

  $('#eventSearch')?.addEventListener('input', filterEvents);
  $('#clearEvents')?.addEventListener('click', () => {
    const body = $('#eventRows');
    if (body) body.replaceChildren();
    setText('eventCount', '00');
    toast('Event view cleared. This does not delete backend logs.');
  });

  const rangeButtons = $$('[data-range]');
  rangeButtons.forEach((button) => button.addEventListener('click', () => {
    state.range = Number(button.dataset.range);
    setPressed(rangeButtons, button);
    const desired = state.range === 60 ? 18 : state.range === 300 ? 28 : 40;
    while (state.chartValues.length < desired) {
      const last = state.chartValues[0] ?? state.requests;
      state.chartValues.unshift(Math.max(10, Math.min(198, last + Math.round((Math.random() - 0.5) * 18))));
    }
    while (state.chartValues.length > desired) state.chartValues.shift();
    drawChart();
    toast(`Chart preview range set to ${state.range === 60 ? '1 minute' : state.range === 300 ? '5 minutes' : '15 minutes'}. Historical backend data is not connected.`);
  }));

  const dialog = $('#infoDialog');
  $('#helpButton')?.addEventListener('click', () => {
    if (typeof dialog?.showModal === 'function') dialog.showModal();
    else toast('This browser does not support the information dialog.');
  });
  $('#closeHelp')?.addEventListener('click', () => dialog?.close());
  dialog?.addEventListener('click', (event) => {
    if (event.target === dialog) dialog.close();
  });

  window.MWSDashboard = {
    updateMetrics(payload = {}) {
      state.liveConnected = true;
      const badge = $('.demo-badge');
      if (badge) {
        badge.classList.add('live-badge');
        badge.innerHTML = '<span></span> LIVE TELEMETRY';
      }
      const map = {
        requestsPerSec: 'requests',
        activeConnections: 'connections',
        queueDepth: 'queue',
        avgLatency: 'latency'
      };
      Object.entries(map).forEach(([incomingKey, stateKey]) => {
        if (Object.prototype.hasOwnProperty.call(payload, incomingKey) && Number.isFinite(Number(payload[incomingKey]))) {
          state[stateKey] = Number(payload[incomingKey]);
        }
      });
      renderMetrics();
      if (payload.cache && typeof payload.cache === 'object') {
        const cacheMap = { hitRatio: 'hitRatio', hits: 'hits', misses: 'misses', evictions: 'evictions', memoryUsedMb: 'memory' };
        Object.entries(cacheMap).forEach(([incomingKey, stateKey]) => {
          if (Object.prototype.hasOwnProperty.call(payload.cache, incomingKey) && Number.isFinite(Number(payload.cache[incomingKey]))) {
            state[stateKey] = Number(payload.cache[incomingKey]);
          }
        });
        renderCache();
      }
      if (payload.cgi && typeof payload.cgi === 'object') {
        const cgiMap = { activePids: 'activePids', timeoutKills: 'timeoutKills', medianRuntimeMs: 'cgiRuntime' };
        Object.entries(cgiMap).forEach(([incomingKey, elementId]) => {
          if (Object.prototype.hasOwnProperty.call(payload.cgi, incomingKey) && Number.isFinite(Number(payload.cgi[incomingKey]))) {
            setText(elementId, elementId === 'cgiRuntime' ? `${payload.cgi[incomingKey]} ms` : payload.cgi[incomingKey]);
          }
        });
      }
      if (payload.acceptor && typeof payload.acceptor === 'object') {
        if (Object.prototype.hasOwnProperty.call(payload.acceptor, 'scheduler')) {
          setText('schedulerLabel', String(payload.acceptor.scheduler).toUpperCase());
        }
        if (Array.isArray(payload.acceptor.workers)) {
          const workerList = $('#workerList');
          if (workerList) {
            workerList.replaceChildren();
            payload.acceptor.workers.forEach((worker, index) => {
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
              fill.style.width = `${Math.max(0, Math.min(100, Number(worker.utilization) || 0))}%`;
              track.appendChild(fill);
              const amount = document.createElement('strong');
              amount.textContent = `${Math.max(0, Math.min(100, Number(worker.utilization) || 0))}%`;
              row.append(name, status, track, amount);
              workerList.appendChild(row);
            });
          }
        }
      }
    },
    addEvent,
    setDemoValues(values = {}) {
      Object.assign(state, values);
      renderMetrics();
      renderCache();
    }
  };

  updateClock();
  renderMetrics();
  renderCache();
  filterEvents();
  window.setInterval(updateClock, 1000);
  window.setInterval(demoTick, 1900);
})();
