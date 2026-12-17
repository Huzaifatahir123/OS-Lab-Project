/*
 * MWS dashboard front-end.
 * This build runs in DEMO mode. It does not read or modify the live C services.
 * When the backend metrics API is agreed, replace the demo adapter at the bottom
 * with fetch() calls or call window.MWSDashboard.updateMetrics(payload).
 */
(() => {
  'use strict';

  const $ = (selector, root = document) => root.querySelector(selector);
  const $$ = (selector, root = document) => [...root.querySelectorAll(selector)];
  const state = {
    running: true,
    startedAt: Date.now(),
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
    eventRows: 6,
    chartValues: [160, 145, 153, 116, 130, 92, 110, 72, 94, 66, 82, 48, 72, 42, 58, 30, 44]
  };

  const toast = (message) => {
    const el = $('#toast');
    if (!el) return;
    el.textContent = message;
    el.classList.add('show');
    clearTimeout(toast.timer);
    toast.timer = setTimeout(() => el.classList.remove('show'), 2600);
  };

  const pad = (number) => String(number).padStart(2, '0');
  const updateClock = () => {
    const now = new Date();
    $('#clock').textContent = `${pad(now.getHours())}:${pad(now.getMinutes())}:${pad(now.getSeconds())}`;
    const seconds = Math.floor((Date.now() - state.startedAt) / 1000) + (18 * 60 + 42);
    $('#uptime').textContent = `${pad(Math.floor(seconds / 3600))}:${pad(Math.floor(seconds / 60) % 60)}:${pad(seconds % 60)}`;
  };

  function setText(id, value) {
    const el = document.getElementById(id);
    if (el) el.textContent = value;
  }

  function drawSparkline() {
    const root = $('#requestSpark');
    if (!root) return;
    const heights = Array.from({ length: 18 }, () => 20 + Math.round(Math.random() * 80));
    root.innerHTML = heights.map(h => `<span style="--h:${h}%"></span>`).join('');
  }

  function drawChart() {
    const values = state.chartValues;
    const step = 1000 / (values.length - 1);
    const points = values.map((value, index) => `${(index * step).toFixed(1)} ${value}`).join(' L');
    const line = `M${points}`;
    $('#chartLine')?.setAttribute('d', line);
    $('#chartArea')?.setAttribute('d', `${line} L1000 220 L0 220 Z`);
    const latest = values[values.length - 1];
    $('#chartPoint')?.setAttribute('cx', '1000');
    $('#chartPoint')?.setAttribute('cy', String(latest));
  }

  function renderMetrics() {
    setText('requestsPerSec', state.requests);
    setText('activeConnections', state.connections);
    setText('queueDepth', state.queue);
    setText('avgLatency', state.latency);
    setText('queuePercent', `${Math.round(state.queue / 128 * 100)}%`);
    $('#connectionTrack').style.width = `${Math.min(100, state.connections / 500 * 100)}%`;
    $('#queueTrack').style.width = `${Math.min(100, state.queue / 128 * 100)}%`;
    setText('peakRate', Math.max(...state.chartValues).toFixed(0));
    setText('averageRate', Math.round(state.chartValues.reduce((a, b) => a + b, 0) / state.chartValues.length));
    drawSparkline();
    drawChart();
  }

  function addEvent(module, code, detail, status = 'OK') {
    const body = $('#eventRows');
    const now = new Date();
    const timestamp = `${pad(now.getHours())}:${pad(now.getMinutes())}:${pad(now.getSeconds())}.${String(now.getMilliseconds()).padStart(3, '0')}`;
    const map = { M1: 'm1-chip', M2: 'm2-chip', M3: 'm3-chip', SH: 'shield-chip' };
    const statusClass = status.includes('429') || status.includes('BLOCK') ? 'result-warn' : status === 'QUEUED' || status === 'EVICTED' ? 'result-info' : 'result-ok';
    const row = document.createElement('tr');
    row.innerHTML = `<td>${timestamp}</td><td><span class="module-chip ${map[module] || 'm1-chip'}">${module}</span></td><td>${code}</td><td>${detail}</td><td><span class="${statusClass}">${status}</span></td>`;
    body.prepend(row);
    while (body.children.length > 20) body.lastElementChild.remove();
    state.eventRows = body.children.length;
    setText('eventCount', pad(state.eventRows));
    applyEventFilter();
  }

  function applyEventFilter() {
    const query = ($('#eventSearch')?.value || '').toLowerCase().trim();
    $$('#eventRows tr').forEach(row => {
      row.hidden = query !== '' && !row.textContent.toLowerCase().includes(query);
    });
  }

  function updateCacheVisuals() {
    setText('hitRatio', `${state.hitRatio}%`);
    setText('cacheHits', state.hits.toLocaleString());
    setText('cacheMisses', state.misses.toLocaleString());
    setText('evictions', state.evictions.toLocaleString());
    setText('memoryUsed', state.memory.toFixed(1));
    $('#cacheDonut').style.background = `conic-gradient(var(--blue) 0 ${state.hitRatio}%, #3b4650 ${state.hitRatio}% 100%)`;
    $('#memoryTrack').style.width = `${Math.min(100, state.memory / 64 * 100)}%`;
  }

  function demoTick() {
    if (!state.running) return;
    state.tick += 1;
    state.requests = Math.max(30, Math.min(198, state.requests + Math.round((Math.random() - .48) * 17)));
    state.connections = Math.max(4, Math.min(78, state.connections + Math.round((Math.random() - .52) * 5)));
    state.queue = Math.max(0, Math.min(90, state.queue + Math.round((Math.random() - .55) * 7)));
    state.latency = Math.max(18, Math.min(120, state.latency + Math.round((Math.random() - .54) * 6)));
    state.chartValues.push(220 - state.requests);
    if (state.chartValues.length > 17) state.chartValues.shift();
    renderMetrics();
    if (state.tick % 4 === 0) {
      const samples = [
        ['M1', 'REQUEST_ACCEPTED', 'GET /index.html · 127.0.0.1', '200 OK'],
        ['M2', 'CGI_COMPLETED', '/cgi-bin/report.py · 184 ms', '200 OK'],
        ['M3', 'CACHE_HIT', '/assets/dashboard.css · 12.4 KB', 'SERVED'],
        ['M1', 'QUEUE_DISPATCH', `request_id=${10482 + state.tick} · worker=WK-0${1 + (state.tick % 4)}`, 'DISPATCHED']
      ];
      const sample = samples[Math.floor(Math.random() * samples.length)];
      addEvent(...sample);
    }
    const load = 20 + Math.round(state.queue / 128 * 45 + state.connections / 500 * 35);
    setText('nodeLoad', `${load}%`);
    $('.node-meter span').style.width = `${load}%`;
  }

  // Navigation active state based on visible panel.
  const navLinks = $$('[data-nav]');
  const sections = navLinks.map(link => document.getElementById(link.dataset.nav)).filter(Boolean);
  if ('IntersectionObserver' in window) {
    const observer = new IntersectionObserver(entries => {
      entries.forEach(entry => {
        if (!entry.isIntersecting) return;
        navLinks.forEach(link => link.classList.toggle('active', link.dataset.nav === entry.target.id));
      });
    }, { rootMargin: '-25% 0px -60% 0px', threshold: 0 });
    sections.forEach(section => observer.observe(section));
  }

  // Scheduler selector — local preview only.
  $$('[data-scheduler]').forEach(button => button.addEventListener('click', () => {
    state.scheduler = button.dataset.scheduler;
    $$('[data-scheduler]').forEach(item => item.classList.toggle('active', item === button));
    setText('schedulerLabel', state.scheduler.toUpperCase());
    addEvent('M1', 'SCHEDULER_CHANGED', `policy=${state.scheduler.toUpperCase()}`, 'UPDATED');
    toast(`Preview scheduler changed to ${state.scheduler.toUpperCase()}. Live backend control is not connected yet.`);
  }));

  // CGI process strategy selector — local preview only.
  $$('[data-cgi-mode]').forEach(button => button.addEventListener('click', () => {
    state.cgiMode = button.dataset.cgiMode;
    $$('[data-cgi-mode]').forEach(item => {
      item.classList.toggle('active', item === button);
      const radio = $('i', item);
      if (radio) radio.textContent = item === button ? '●' : '○';
    });
    addEvent('M2', 'PROCESS_STRATEGY', `mode=${state.cgiMode === 'prefork' ? 'PRE-FORKED WARM POOL' : 'FORK-ON-DEMAND'}`, 'UPDATED');
    toast('CGI strategy changed in preview only. M2 backend is not controlled by this button yet.');
  }));

  // Cache eviction policy selector — local preview only.
  $$('[data-cache-policy]').forEach(button => button.addEventListener('click', () => {
    state.cachePolicy = button.dataset.cachePolicy;
    $$('[data-cache-policy]').forEach(item => item.classList.toggle('active', item === button));
    addEvent('M3', 'EVICTION_POLICY', `policy=${state.cachePolicy.toUpperCase()}`, 'UPDATED');
    toast(`Cache policy preview: ${state.cachePolicy.toUpperCase()}. Live M3 control is not connected yet.`);
  }));

  $('#rateLimitSlider')?.addEventListener('input', event => {
    state.maxRequests = Number(event.target.value);
    setText('rateLimitValue', state.maxRequests);
  });
  $('#rateLimitSlider')?.addEventListener('change', () => {
    addEvent('SH', 'RATE_LIMIT_UPDATED', `max_requests_per_sec=${state.maxRequests}`, 'UPDATED');
    toast(`Preview limit set to ${state.maxRequests} requests/sec per IP. Backend update is not connected yet.`);
  });

  $('#lockdownToggle')?.addEventListener('click', event => {
    state.lockdown = !state.lockdown;
    const button = event.currentTarget;
    button.setAttribute('aria-checked', String(state.lockdown));
    $('#shield').classList.toggle('lockdown', state.lockdown);
    setText('shieldState', state.lockdown ? 'LOCKDOWN PREVIEW' : 'GUARD ACTIVE');
    addEvent('SH', state.lockdown ? 'EMERGENCY_LOCKDOWN' : 'LOCKDOWN_RELEASED', 'operator action · dashboard preview', state.lockdown ? 'PREVIEW ON' : 'PREVIEW OFF');
    toast(state.lockdown ? 'Emergency lockdown preview enabled. No live traffic has been blocked.' : 'Lockdown preview released.');
  });

  $('#ipTable')?.addEventListener('click', event => {
    const button = event.target.closest('[data-unban]');
    if (!button) return;
    const row = button.closest('.ip-row');
    const ip = $('code', row)?.textContent || 'unknown IP';
    row.remove();
    const count = $$('#ipTable .ip-row').length;
    setText('bannedCount', `${pad(count)} ENTRIES`);
    addEvent('SH', 'IP_UNBAN_PREVIEW', `${ip} · removed from local sample list`, 'PREVIEW');
    toast(`${ip} removed from the dashboard sample list only. Shared-memory blacklist is unchanged.`);
  });

  $('#flushCache')?.addEventListener('click', () => {
    addEvent('M3', 'CACHE_FLUSH_REQUESTED', 'manual snapshot flush · dashboard preview', 'QUEUED');
    toast('Snapshot flush request shown in preview. Connect M3 SIGUSR1/control endpoint to perform a real flush.');
  });

  $('#eventSearch')?.addEventListener('input', applyEventFilter);
  $('#clearEvents')?.addEventListener('click', () => {
    $('#eventRows').innerHTML = '';
    setText('eventCount', '00');
    toast('Event stream view cleared. This does not delete backend logs.');
  });

  $$('[data-range]').forEach(button => button.addEventListener('click', () => {
    $$('[data-range]').forEach(item => item.classList.toggle('active', item === button));
    const range = button.dataset.range;
    toast(`Chart range set to ${range === '60' ? '1 minute' : range === '300' ? '5 minutes' : '15 minutes'} in preview. Connect historical metrics to populate real ranges.`);
  }));

  const dialog = $('#infoDialog');
  $('#helpButton')?.addEventListener('click', () => dialog?.showModal());
  $('#closeHelp')?.addEventListener('click', () => dialog?.close());

  // Public integration hook: a future backend bridge can update these fields.
  // Example: window.MWSDashboard.updateMetrics({ requestsPerSec: 90, activeConnections: 8 });
  window.MWSDashboard = {
    updateMetrics(payload = {}) {
      const allowed = ['requestsPerSec', 'activeConnections', 'queueDepth', 'avgLatency'];
      allowed.forEach(key => {
        if (Number.isFinite(Number(payload[key]))) {
          const stateKey = { requestsPerSec: 'requests', activeConnections: 'connections', queueDepth: 'queue', avgLatency: 'latency' }[key];
          state[stateKey] = Number(payload[key]);
        }
      });
      renderMetrics();
      if (payload.cache) {
        if (Number.isFinite(Number(payload.cache.hitRatio))) state.hitRatio = Number(payload.cache.hitRatio);
        if (Number.isFinite(Number(payload.cache.hits))) state.hits = Number(payload.cache.hits);
        if (Number.isFinite(Number(payload.cache.misses))) state.misses = Number(payload.cache.misses);
        if (Number.isFinite(Number(payload.cache.evictions))) state.evictions = Number(payload.cache.evictions);
        if (Number.isFinite(Number(payload.cache.memoryUsedMb))) state.memory = Number(payload.cache.memoryUsedMb);
        updateCacheVisuals();
      }
    },
    addEvent
  };

  updateClock();
  renderMetrics();
  updateCacheVisuals();
  setInterval(updateClock, 1000);
  setInterval(demoTick, 1700);
})();
