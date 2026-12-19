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
    latencyValues: [],
    range: 60,
    cache: null,
    cgi: null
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

  // Keep a single timeline for the plot, hover details and activity rows.
  const history = [];
  const plot = $('.traffic-chart');
  const stage = $('.chart-stage');
  const tip = document.createElement('div');
  tip.className = 'sample-tip';
  tip.id = 'sampleTip';
  tip.setAttribute('role','tooltip');
  const guide = document.createElement('div');
  guide.className = 'sample-guide';
  guide.appendChild(document.createElement('i'));
  stage.append(guide,tip);
  plot.setAttribute('tabindex','0');
  plot.setAttribute('aria-describedby',tip.id);
  plot.setAttribute('aria-label','Request volume. Use arrow keys to inspect samples. Escape clears selection.');
  let visibleSamples=[], selected=null, locked=false;
  const clockText = t => [t.getHours(),t.getMinutes(),t.getSeconds()].map(pad).join(':');
  const plural = (n,word) => n+' '+word+(n===1?'':'s');
  function clearSample() {
    selected=null;
    locked=false;
    guide.hidden=tip.hidden=true;
    $$('#eventRows .sample-match').forEach(row=>row.classList.remove('sample-match'));
  }
  clearSample();

  function inspectSample(s) {
    if(!s) return clearSample();
    selected=s;
    const w=plot.clientWidth, h=plot.clientHeight;
    const x=w*s.x/900, y=h*s.y/240;
    guide.hidden=tip.hidden=false;
    guide.style.left=x+'px';
    guide.firstChild.style.top=y+'px';
    tip.replaceChildren();
    function line(tag,text) {
      const el=document.createElement(tag);
      el.textContent=text;
      tip.append(el);
    }
    line('small',clockText(s.at)+(locked?'  ·  PINNED':'  ·  SAMPLE'));
    line('strong',s.rate.toFixed(2)+' req/s');
    line('span',plural(s.delta,'request')+' in '+s.seconds.toFixed(2)+' s');
    if(s.hits!=null) line('span',plural(s.hits,'hit')+' · '+s.misses+(s.misses===1?' miss':' misses'));
    if(s.cgi!=null) line('span',s.cgi+' CGI · '+s.queue+' queued');
    line('span',s.busy+'/'+s.online+' workers busy at poll');
    const tw=tip.offsetWidth;
    tip.style.left=Math.max(0,Math.min(w-tw,x+tw+16<=w?x+14:x-tw-14))+'px';
    tip.style.top=Math.max(0,Math.min(h-tip.offsetHeight,y-tip.offsetHeight/2))+'px';
    $$('#eventRows tr').forEach(row=>row.classList.toggle('sample-match',row.dataset.sample===String(s.t)));
  }
  function nearest(e) {
    const r=plot.getBoundingClientRect();
    if(!r.width || !visibleSamples.length) return null;
    const x=900*(e.clientX-r.left)/r.width;
    return visibleSamples.reduce((a,b)=>Math.abs(a.x-x)<Math.abs(b.x-x)?a:b);
  }
  plot.addEventListener('pointermove',e=>{if(!locked && e.pointerType!=='touch') inspectSample(nearest(e));});
  plot.addEventListener('pointerleave',()=>{if(!locked)clearSample();});
  plot.addEventListener('click',e=>{
    const s=nearest(e);
    if(!s || (locked && s===selected)) return clearSample();
    locked=true;
    inspectSample(s);
  });
  plot.addEventListener('keydown',e=>{
    if(e.key==='Escape') return clearSample();
    if(!['ArrowLeft','ArrowRight','Home','End'].includes(e.key)||!visibleSamples.length)return;
    e.preventDefault();
    const last=visibleSamples.length-1;
    let i=selected?visibleSamples.indexOf(selected)+(e.key==='ArrowLeft'?-1:1):last;
    if(e.key==='Home') i=0;
    if(e.key==='End') i=last;
    locked=true;
    inspectSample(visibleSamples[Math.max(0,Math.min(last,i))]);
  });
  document.addEventListener('keydown',e=>{if(e.key==='Escape')clearSample();});
  window.addEventListener('resize',()=>{if(selected)inspectSample(selected);});

  function deltaOf(a,b,key) {
    return Number.isFinite(a?.[key]) && Number.isFinite(b?.[key]) && a[key]>=b[key] ? a[key]-b[key] : null;
  }
  function drawChart() {
    const end=history.at(-1)?.t??0;
    visibleSamples=history.filter(s=>s.t>=end-state.range*1000);
    const values=visibleSamples.map(s=>s.rate);
    const span=end-(visibleSamples[0]?.t??end);
    const maxValue=Math.max(4,Math.ceil(Math.max(0,...values)/4)*4);
    const width=900,height=240;
    visibleSamples.forEach(s=>{
      s.x=span?width*(1-(end-s.t)/span):width;
      s.y=height*(1-s.rate/maxValue);
    });
    const path=visibleSamples.map((s,i)=>(i?'L':'M')+s.x.toFixed(2)+' '+s.y.toFixed(2)).join(' ');
    $('#chartLine').setAttribute('d',path||'M0 240');
    $('#chartArea').setAttribute('d',values.length>1?path+' L900 240 L0 240 Z':'M0 240');
    const marker=$('#chartPoint');
    marker.style.display=values.length?'':'none';
    marker.setAttribute('cx',width);
    marker.setAttribute('cy',visibleSamples.at(-1)?.y??height);
    for(let i=0;i<4;i++){
      setText('chartAxis'+i,maxValue*(4-i)/4);
      const sec=Math.round(span*(4-i)/4000);
      setText('chartLabel'+i,!sec?'':sec<60?'−'+sec+'s':'−'+Math.floor(sec/60)+':'+pad(sec%60));
    }
    const seconds=visibleSamples.reduce((sum,s)=>sum+s.seconds,0);
    setText('peakRate',values.length?Math.max(...values).toFixed(1):'—');
    setText('averageRate',seconds?(visibleSamples.reduce((sum,s)=>sum+s.delta,0)/seconds).toFixed(1):'—');
    setText('sampleCount',values.length);
    if(selected) inspectSample(visibleSamples.includes(selected)?selected:null);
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
    setWidth('connectionTrack', Math.min(100, (state.connections / (state.workersOnline+state.queueCapacity)) * 100));
    setWidth('queueTrack', (state.queue / state.queueCapacity) * 100);
    const busyPercent = state.workersOnline > 0 ? (state.workersBusy / state.workersOnline) * 100 : 0;
    setText('nodeLoad', `${Math.round(busyPercent)}%`);
    setWidth('nodeLoadTrack', busyPercent);
    setText('workersOnline',state.workersOnline);
    setText('schedulerLabel', state.scheduler);
    drawBars($('#requestSpark'), history.slice(-12).map(s=>s.rate), '');
    drawBars($('#latencyBars'), state.latencyValues.map(v=>100*v/Math.max(0.001,...state.latencyValues)), '');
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
    setText('hitRatio', cache.hits+cache.misses===0?'—':`${ratio.toFixed(1)}%`);
    setText('cacheHits', Number(cache.hits || 0).toLocaleString());
    setText('cacheMisses', Number(cache.misses || 0).toLocaleString());
    setText('evictions', Number(cache.evictions || 0).toLocaleString());
    setText('memoryUsed', Number(cache.memoryUsedMb).toFixed(3));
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
    if (/^[45]/.test(value) || value.includes('429') || value.includes('BLOCK') || value.includes('DENIED')) return 'warning';
    if (['SAMPLE','INFO'].includes(value)||value.includes('QUEUE') || value.includes('DISPATCH') || value.includes('EVICT')) return 'info';
    return 'success';
  }

  function addEvent(moduleName, eventName, detail, result = 'OK') {
    const body = $('#eventRows');
    if (!body) return;
    const placeholder = $('.empty-events', body);
    if (placeholder) placeholder.remove();
    const now = eventStamp?.at??new Date();
    const row = document.createElement('tr');
    if(eventStamp) row.dataset.sample=String(eventStamp.t);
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
    row.title=detail;
    body.prepend(row);
    while (body.children.length > 150) body.lastElementChild.remove();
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

  let eventStamp=null;
  function recordInterval(p,t) {
    const old=previous;
    const at=new Date();
    eventStamp={at,t};
    const total=Number(p.requestsTotal);
    const restart=old?.acceptor && (p.uptimeSeconds<old.uptimeSeconds || total<old.requestsTotal);
    if(restart) {
      history.length=0;
      state.latencyValues=[];
      addEvent('M1','Listener restarted','New measurement window','INFO');
    }
    state.requestsPerSec=0;
    if(!restart && old?.acceptor && t>lastSampleTime) {
      const seconds=(t-lastSampleTime)/1000, delta=total-old.requestsTotal;
      const hits=deltaOf(p.cache,old.cache,'hits'),misses=deltaOf(p.cache,old.cache,'misses');
      const cgi=deltaOf(p.cgi,old.cgi,'count');
      const rate=delta/seconds;
      state.requestsPerSec=rate;
      history.push({t,at,seconds,delta,rate,hits:misses==null?null:hits,misses,cgi,
        busy:p.acceptor.workersBusy,online:p.acceptor.workersOnline,queue:p.queueDepth});
      while(history.length && history[0].t<t-900000)history.shift();
      if(delta) addEvent('M1','Completed',plural(delta,'request')+' · '+rate.toFixed(2)+' req/s','SAMPLE');
      if(p.cache && old.cache) {
        if(hits==null||misses==null) addEvent('M3','Counters reset','New cache window','INFO');
        else if(hits||misses) addEvent('M3','Cache lookups',plural(hits,'hit')+' · '+misses+(misses===1?' miss':' misses'),'SAMPLE');
        const evicted=deltaOf(p.cache,old.cache,'evictions');
        if(evicted) addEvent('M3','Eviction',plural(evicted,'object'),p.cache.policy.toUpperCase());
      }
      if(cgi) addEvent('M2',cgi===1?'CGI result':cgi+' CGI · latest',p.cgi.script+' · '+p.cgi.durationMs+' ms',p.cgi.status);
      const timed=deltaOf(p.cgi,old.cgi,'timeouts');
      if(timed) addEvent('M2','Timeout',plural(timed,'timeout'),'504');
      if(p.shield && old.shield) {
        const byIp=new Map(old.shield.entries.map(e=>[e.ip,e]));
        for(const e of p.shield.entries) {
          const before=byIp.get(e.ip);
          const n=e.blocked-(before?.blocked??0);
          if(n>0) addEvent('SH','Rate limited',e.ip+' · '+plural(n,'request'),'429');
          if(e.banned!==!!before?.banned) addEvent('SH',e.banned?'IP banned':'Ban ended',e.ip,e.banned?'BLOCKED':'OPEN');
        }
        if(p.shield.lockdown!==old.shield.lockdown) addEvent('SH','Lockdown',p.shield.lockdown?'Enabled':'Disabled',p.shield.lockdown?'BLOCKED':'OPEN');
      }
      for(const [mod,name,a,b] of [
        ['M1','Scheduler',old.acceptor.scheduler,p.acceptor.scheduler],
        ['M2','CGI mode',old.cgi?.mode,p.cgi?.mode],
        ['M3','Cache policy',old.cache?.policy,p.cache?.policy],
        ['SH','Token rate',old.shield?.rate,p.shield?.rate]
      ]) if(a!=null && b!=null && a!==b) addEvent(mod,name,a+' → '+b,'APPLIED');
    }
    lastSampleTime=t;
    state.totalRequests=total;
    eventStamp=null;
  }

  let lastSampleTime = 0;

  function updateMetrics(payload) {
    if (!payload || payload.source !== 'm1') throw new Error('Unexpected metrics response');
    const now = performance.now();
    if(!Number.isFinite(payload.requestsTotal)||!payload.acceptor) throw Error('Incomplete metrics');
    recordInterval(payload,now);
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
    state.latencyValues.push(state.latency);
    if(state.latencyValues.length>10) state.latencyValues.shift();
    window.MWS_METRICS = payload;
    state.connected = true;
    modules(payload);
    setText('snapshotM1', 'ONLINE');
    setWidth('snapshotM1Bar', 100);
    renderMetrics();
    updateClock();
  }

  let polling=false;
  async function pollMetrics() {
    if(polling)return; polling=true;
    try {
      const response = await fetch(`/api/metrics?_=${Date.now()}`, {
        method: 'GET', signal: AbortSignal.timeout(4500),
        cache: 'no-store',
        headers: { Accept: 'application/json' }
      });
      if (!response.ok) throw new Error(`Metrics endpoint returned HTTP ${response.status}`);
      const payload = await response.json();
      updateMetrics(payload);
    } catch (error) {
      state.connected=false;
      window.MWS_METRICS=null;
      lastSampleTime=0;
      history.length=0; state.latencyValues=[]; state.workers=[];
      modules({});
      setConnectionStatus('offline','METRICS UNAVAILABLE');
      setText('snapshotM1','OFFLINE'); setWidth('snapshotM1Bar',0);
      for(const key of ['uptime','schedulerLabel','capacity','slots','requestTrend']) setText(key,'—');
      renderMetrics();
      console.warn('MWS metrics polling failed:', error.message);
    } finally {polling=false;}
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

  let previous;
  function modules(p) {
    const {cgi,cache,shield}=p;
    const status=[p.acceptor && 'M1',cgi && 'M2',cache && 'M3',shield && 'SH'].filter(Boolean);
    const summary=status.length ? status.join(' · ')+' LIVE' : 'OFFLINE';
    if(p.acceptor) {
      setConnectionStatus('live',summary);
      setText('capacity',state.queueCapacity);
      setText('slots',state.queueCapacity);
      setText('requestTrend',p.requestsTotal+' TOTAL');
    }
    setText('snapshotStatus',summary);
    $('.section-side-note').textContent=summary;
    for(const [id,obj] of [['M2',cgi],['M3',cache],['Shield',shield]]) {
      setText('snapshot'+id,obj?'ONLINE':'UNAVAILABLE');
      setWidth(id==='Shield'?'shieldTrack':'bar'+id,obj?100:0);
    }
    for(const b of $$('[data-scheduler],[data-cache-policy],[data-cgi-mode]')) {
      const key=Object.keys(b.dataset)[0];
      const val={scheduler:p.acceptor?.scheduler?.toLowerCase(),cachePolicy:cache?.policy,cgiMode:cgi?.mode}[key];
      const yes=b.dataset[key]===val;
      b.disabled=!p.controls||!val;
      b.classList.toggle('active',yes);
      b.setAttribute('aria-pressed',String(yes));
      if($('i',b)) $('i',b).textContent=yes?'✓':'○';
    }
    state.cache=cache;
    renderCache();
    setText('maxMb',cache?.capacityMb??'—');
    $('#cacheDonut').setAttribute('aria-label','Hit ratio '+$('#hitRatio').textContent);
    $('#flushCache').disabled=!cache||!p.controls;
    setText('activePids',cgi?.pids.length??'—');
    setText('timeoutKills',cgi?.timeouts??'—');
    setText('cgiRuntime',cgi?.count?cgi.durationMs+' ms':'—');
    $('#cgi .subsection-heading small').textContent=cgi?cgi.mode==='prefork'?'WARM POOL':'ON DEMAND':'UNAVAILABLE';
    $('#cgi .process-heading small').textContent=cgi?cgi.count+' RESULTS':'—';
    $('#cgi .process-list').textContent=cgi?('Running PIDs · '+(cgi.pids.join(', ')||'none')+'\n'+
      (cgi.count?cgi.script+'  ·  HTTP '+cgi.status+'  ·  exit '+cgi.exitCode:'Waiting for a script')):'CGI telemetry unavailable';
    previous=p;
    const slider=$('#rateLimitSlider'),toggle=$('#lockdownToggle');
    slider.disabled=toggle.disabled=!shield||!p.controls;
    if(shield && document.activeElement!==slider) slider.value=shield.rate;
    setText('rateLimitValue',shield?.rate??'—');
    $('.burst-label').textContent='BURST '+(shield?.burst??'—');
    toggle.setAttribute('aria-checked',String(!!shield?.lockdown));
    $('#shield').classList.toggle('lockdown',!!shield?.lockdown);
    setText('shieldState',!shield?'UNAVAILABLE':shield.lockdown?'LOCKDOWN':'ACTIVE');
    const list=$('#ipTable');
    list.replaceChildren();
    setText('bannedCount',shield?shield.entries.filter(e=>e.banned).length+' BANNED':'—');
    if(!shield?.entries.length)list.textContent=shield?'No tracked addresses':'Rate telemetry unavailable';
    for(const e of shield?.entries||[]) {
      const row=document.createElement('div');
      row.textContent=e.ip+' · '+e.blocked+' blocked · '+(e.banned?'banned':e.tokens.toFixed(1)+' tokens at last request');
      if(e.banned&&p.controls) {
        const b=document.createElement('button');
        b.className='outline-button'; b.textContent='Unban';
        b.onclick=()=>command('unban='+e.ip);
        row.append(b);
      }
      list.append(row);
    }
  }
  async function command(body) {
    try {
      const r=await fetch('/api/control',{method:'POST',headers:{'Content-Type':'application/x-mws'},body,signal:AbortSignal.timeout(4000)});
      if(!r.ok || !(await r.json()).accepted)throw Error();
      addEvent(/^(lock|unlock|rate=|unban=)/.test(body)?'SH':/^(lru|lfu|flush)$/.test(body)?'M3':/^(prefork|ondemand)$/.test(body)?'M2':'M1','Command accepted',body,'ACCEPTED');
      toast('Accepted · '+body);
      setTimeout(pollMetrics,350);
    } catch {toast('Command unavailable. Check the connection and queue.');}
  }
  for(const b of $$('[data-scheduler],[data-cache-policy],[data-cgi-mode]'))
    b.onclick=()=>command(Object.values(b.dataset)[0]);
  $('#rateLimitSlider').onchange=e=>command('rate='+e.target.value);
  $('#lockdownToggle').onclick=()=>command(previous.shield.lockdown?'unlock':'lock');
  $('#flushCache').onclick=()=>{if(confirm('Save the snapshot and reset M3 counters?')) command('flush');};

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
    clearSample();
    drawChart();
  }));

  const dialog = $('#infoDialog');
  $('#helpButton')?.addEventListener('click', () => dialog?.showModal?.());
  $('#closeHelp')?.addEventListener('click', () => dialog?.close());
  dialog?.addEventListener('click', (event) => { if (event.target === dialog) dialog.close(); });

  window.MWSDashboard = {
    updateMetrics,
    addEvent,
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
