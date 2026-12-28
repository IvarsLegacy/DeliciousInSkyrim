/* Delicious in Skyrim - block 7 (11.12.2026): skill tree "Lumi's Lessons" (DESIGN/21_Skillbaum.md 8). Radial: centre node, 9 branches
 * outwards, concentric rings gated by renown rank. Icons: icons/<icon>.png (a neat placeholder with initials until the file exists).
 * Unlearned = grey / dim, learnable = grey with a gentle glow, learned = full colour + golden glow.
 * C++ -> JS: DIS.receive("skills.init" | "skills.state" | "skills.result" | "skills.close", payload), DIS.input(action, pressed, device)
 * JS -> C++: dis_skills_ready, dis_skills_action {op: "learn", id}, dis_skills_sound, dis_skills_close, dis_skills_log
 * Controller: left stick / D-pad up-down move between nodes, A learn, B close. Keyboard: arrows / WASD, Enter, Insert / Esc. Mouse.
 * Plain ES5 (Ultralight). Texts English. */
(function () {
  'use strict';
  var W = 3500, C = 1750, RING_R = [0, 440, 770, 1100, 1430], GAP = 178;   // 11.12. (user): big pannable map, px in world space
  var V = { x: 0, y: 0, z: 1, drag: null };
  var REPEAT_DELAY = 300, REPEAT_RATE = 140;
  var S = { st: null, sel: 'lumis_blessing', device: 'kbm', pos: {}, held: {}, toastT: null };

  function $(id) { return document.getElementById(id); }
  function esc(s) { return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) { return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]; }); }
  function call(name, obj) { var f = window[name]; if (typeof f === 'function') { try { f(JSON.stringify(obj || {})); } catch (e) { /* ignore */ } } }
  function sound(id) { call('dis_skills_sound', { id: id }); }
  function node(id) { var n = S.st && S.st.nodes; for (var i = 0; n && i < n.length; i++) if (n[i].id === id) return n[i]; return null; }
  function branches() { return (S.st && S.st.branches) || []; }
  function branchIdx(id) { var b = branches(); for (var i = 0; i < b.length; i++) if (b[i].id === id) return i; return 0; }
  function roman(n) { return ['', 'I', 'II', 'III', 'IV'][n] || String(n); }
  function initials(name) { var w = String(name || '?').split(/\s+/); return (w[0].charAt(0) + (w[1] ? w[1].charAt(0) : '')).toUpperCase(); }

  // ---- layout (12.12., user: single clear branches, nothing overlaps): every node has one parent; every leaf gets its own lane, a parent
  // sits in the middle of its children, then the nodes of one ring are pushed apart until they keep the distance GAP
  function layout() {
    S.pos = {}; S.blab = {};
    var kids = {}, lane = 0, ang = {}, nodes = S.st.nodes || [];
    nodes.forEach(function (n) { if (n.branch === 'center') { S.pos[n.id] = { x: C, y: C }; return; } var p = parentsOf(n)[0]; (kids[p] = kids[p] || []).push(n); });
    function place(n) {
      var k = kids[n.id] || [];
      if (!k.length) { ang[n.id] = lane; lane += 1; return lane - 1; }
      var sum = 0; k.forEach(function (c) { sum += place(c); });
      return (ang[n.id] = sum / k.length);
    }
    branches().forEach(function (b) {
      var from = lane; (kids.lumis_blessing || []).forEach(function (n) { if (n.branch === b.id) place(n); });
      S.blab[b.id] = (from + lane - 1) / 2; lane += 0.7;   // gap between two branches
    });
    var first = S.blab[(branches()[0] || {}).id] || 0, deg = function (l) { return (l - first) * 2 * Math.PI / Math.max(1, lane) - Math.PI / 2; };
    for (var b in S.blab) S.blab[b] = deg(S.blab[b]);
    for (var id in ang) ang[id] = deg(ang[id]);
    for (var ring = 1; ring < RING_R.length; ring++) {   // a line that crosses this ring (node farther out, parent = centre) keeps its own free place here
      var r = RING_R[ring], g = nodes.filter(function (n) { return n.branch !== 'center' && (n.ring === ring || n.ring > ring && parentsOf(n)[0] === 'lumis_blessing'); }).map(function (n) { return { id: n.id, a: ang[n.id], on: n.ring === ring }; });
      g.sort(function (p, q) { return p.a - q.a; });
      for (var it = 0; it < 200 && g.length > 1; it++) {
        var moved = false;
        for (var i = 0; i < g.length; i++) {
          var p = g[i], q = g[(i + 1) % g.length], d = q.a - p.a + (i + 1 === g.length ? 2 * Math.PI : 0), need = GAP / r - d;
          if (need > 0.0005) { p.a -= need / 2; q.a += need / 2; moved = true; }
        }
        if (!moved) break;
      }
      g.forEach(function (n) { ang[n.id] = n.a; if (n.on) S.pos[n.id] = { x: C + r * Math.cos(n.a), y: C + r * Math.sin(n.a) }; });
    }
  }

  // fix 11.12. b: free spot for a ring band label (box w x 30 px centred on the ring); clearance = distance of the box to the nearest
  // node circle (96 px + pips) or placed label box; the best angle wins, near-ties go to the lower half of the map
  function boxDist(px, py, b) {
    var dx = Math.max(b.x0 - px, 0, px - b.x1), dy = Math.max(b.y0 - py, 0, py - b.y1);
    return Math.sqrt(dx * dx + dy * dy);
  }
  function ringLabelPos(rr, w, placed) {
    var best = null;
    for (var deg = 0; deg < 360; deg += 2) {
      var a = deg * Math.PI / 180, x = C + rr * Math.cos(a), y = C + rr * Math.sin(a);
      var b = { x0: x - w / 2, x1: x + w / 2, y0: y - 15, y1: y + 15 }, clear = 1e9;
      for (var id in S.pos) {
        var q = S.pos[id], nr = id === 'lumis_blessing' ? 66 : 58;
        clear = Math.min(clear, boxDist(q.x, q.y, b) - nr);
      }
      placed.forEach(function (o) {
        var dx = Math.max(o.x0 - b.x1, 0, b.x0 - o.x1), dy = Math.max(o.y0 - b.y1, 0, b.y0 - o.y1);
        clear = Math.min(clear, Math.sqrt(dx * dx + dy * dy) - 10);
      });
      var score = Math.min(clear, 120) + 8 * Math.sin(a);
      if (!best || score > best.score) best = { score: score, x: x, y: y, box: b };
    }
    return best;
  }

  function parentsOf(n) {   // exactly one predecessor per node (skills.json values.after), else the centre
    if (n.branch === 'center') return [];
    return [n.after && node(n.after) ? n.after : 'lumis_blessing'];
  }

  function render() {
    var st = S.st; if (!st) return;
    layout();
    $('points').innerHTML = 'Skill points: <b>' + st.points + '</b>';
    $('renown').textContent = 'Renown: ' + st.renownName + ' (rank ' + st.renown + ')';
    // rings + lines
    var svg = '', placed = [];
    (st.rings || []).forEach(function (r) {
      if (r.ring <= 0) return; var rr = RING_R[Math.min(r.ring, 4)];
      svg += '<circle class="ring' + (r.open ? ' open' : '') + '" cx="' + C + '" cy="' + C + '" r="' + rr + '"/>';
      // fix 11.12. b (user: the band labels still covered nodes at the bottom): the label goes to the point of its ring with the most
      // free room - every 2 degrees the label box is tested against all node circles and the labels already placed; ties prefer the bottom
      var txt = (r.open ? '' : 'LOCKED - ') + 'RENOWN: ' + String(r.name || '').toUpperCase(), p = ringLabelPos(rr, txt.length * 16 + 10, placed);
      placed.push(p.box);
      svg += '<text class="rtxt' + (r.open ? ' open' : '') + '" x="' + p.x + '" y="' + (p.y + 8) + '" text-anchor="middle">' + esc(txt) + '</text>';
    });
    st.nodes.forEach(function (n) {
      parentsOf(n).forEach(function (pid) {
        var a = S.pos[pid], b = S.pos[n.id], p = node(pid); if (!a || !b) return;
        var lit = n.rank > 0 && p && p.rank > 0;
        svg += '<line class="' + (lit ? 'lit' : '') + '" x1="' + a.x + '" y1="' + a.y + '" x2="' + b.x + '" y2="' + b.y + '"/>';
      });
    });
    $('lines').innerHTML = svg;
    var rl = '';
    // 11.12. abends: ring names in a legend (bottom left) - on the 12 o'clock axis they covered the Foraging nodes
    var lg = '';
    (st.rings || []).forEach(function (r) { if (r.ring > 0) lg += '<div class="rlab' + (r.open ? ' open' : '') + '">Ring ' + r.ring + ' · ' + esc(r.name) + '</div>'; });
    if (lg) rl += '<div class="rlegend">' + lg + '</div>';
    var bl = '';
    branches().forEach(function (b) {
      var a = S.blab[b.id], r = RING_R[4] + 170;
      bl += '<div class="blab" style="left:' + (C + r * Math.cos(a)) + 'px;top:' + (C + r * Math.sin(a)) + 'px;color:' + esc(b.color || '#cdbf9f') + '">' + esc(b.name) + '</div>';
    });
    $('rings').innerHTML = rl; $('blabs').innerHTML = bl;
    // nodes
    var h = '';
    st.nodes.forEach(function (n) {
      var p = S.pos[n.id]; if (!p) return;
      var cls = 'node ' + n.state + (n.partial ? ' partial' : '') + (n.branch === 'center' ? ' center' : '') + (S.sel === n.id ? ' sel' : '');
      var pips = n.ranks > 1 ? '<span class="pips">' + new Array(n.rank + 1).join('●') + new Array(n.ranks - n.rank + 1).join('○') + '</span>' : '';
      h += '<div class="' + cls + '" data-id="' + esc(n.id) + '" style="left:' + p.x + 'px;top:' + p.y + 'px" title="' + esc(n.name) + '">' +
        '<img src="icons/' + esc(n.icon) + '.png" alt="" onerror="this.style.display=\'none\';this.nextSibling.style.display=\'block\'"><span class="ph" style="display:none">' + esc(initials(n.name)) + '</span>' + pips + '</div>';
    });
    $('nodes').innerHTML = h;
    Array.prototype.forEach.call(document.querySelectorAll('.node'), function (el) {
      el.addEventListener('click', function () { if (V.moved) return; var id = this.getAttribute('data-id'); if (S.sel === id) learn(); else { S.sel = id; sound('select'); render(); } });
    });
    renderDetail();
    $('footer').innerHTML = S.device === 'gamepad' ? '<span><b>Left stick</b> move</span><span><b>A</b> learn</span><span><b>B</b> close</span>'
      : '<span><b>Arrows / WASD</b> move</span><span><b>Enter</b> learn</span><span><b>Esc</b> close</span><span>Mouse: drag the map, wheel zoom, click a node, click again to learn</span>';
    applyView(false);
  }

  function renderDetail() {
    var n = node(S.sel), st = S.st, d = '';
    if (!n) { $('detail').innerHTML = ''; return; }
    var br = branches()[branchIdx(n.branch)];
    d += '<h2>' + esc(n.name) + (n.ranks > 1 ? ' ' + roman(Math.max(1, Math.min(n.ranks, n.rank + (n.rank < n.ranks ? 1 : 0)))) : '') + '</h2>';
    d += '<div class="sub">' + esc(n.branch === 'center' ? 'Centre' : (br ? br.name : n.branch)) + ' · Ring ' + n.nextRing + (n.ranks > 1 ? ' · Rank ' + n.rank + ' / ' + n.ranks : '') + '</div>';
    d += '<div class="desc">' + esc(n.desc) + '</div>';
    var ring = (st.rings || [])[n.nextRing];
    if (ring) d += '<div class="kv"><span>Needs renown</span><span class="' + (ring.open ? 'ok' : 'bad') + '">' + esc(ring.name) + ' (rank ' + ring.rank + ')</span></div>';
    d += '<div class="kv"><span>State</span><span class="' + (n.state === 'learned' ? 'ok' : n.state === 'locked' ? 'bad' : '') + '">' +
      (n.state === 'learned' ? 'learned' : n.state === 'learnable' ? 'can be learned' : n.state === 'reachable' ? 'needs a skill point' : esc(n.why || 'locked')) + '</span></div>';
    d += '<div class="kv"><span>Free skill points</span><span>' + st.points + '</span></div>';
    var can = st.learnMode && n.state === 'learnable';
    d += '<div id="learn" class="' + (can ? '' : 'dis') + '">' + (n.state === 'learned' ? 'LEARNED' : st.learnMode ? 'LEARN (1 point)' : 'Talk to Lumi to learn') + '</div>';
    if (!st.learnMode) d += '<div class="sub" style="margin-top:1vh">Viewing only - ask Lumi: "I want to learn something."</div>';
    $('detail').innerHTML = d;
    var b = $('learn'); if (b) b.addEventListener('click', learn);
  }

  // ---- pan / zoom (11.12., user: no squeezed tree - drag, scroll, follow the selection)
  function applyView(anim) {
    var w = $('world'); if (!w) return;
    w.className = anim ? 'anim' : '';
    w.style.transform = 'translate(' + V.x + 'px,' + V.y + 'px) scale(' + V.z + ')';
    $('zoomhint').textContent = Math.round(V.z * 100) + ' %';
  }
  function centerOn(id, anim) {
    var p = S.pos[id], t = $('tree'); if (!p || !t) return;
    V.x = t.clientWidth / 2 - p.x * V.z; V.y = t.clientHeight / 2 - p.y * V.z; applyView(anim);
  }
  function fitZoom() { var t = $('tree'); if (!t) return; V.z = Math.max(0.35, Math.min(0.8, Math.min(t.clientWidth, t.clientHeight) / 2300)); }
  function initPan() {
    var t = $('tree');
    t.addEventListener('mousedown', function (e) { if (e.button !== 0) return; V.drag = { x: e.clientX, y: e.clientY, vx: V.x, vy: V.y }; V.moved = false; });
    document.addEventListener('mousemove', function (e) {
      if (!V.drag) return; var dx = e.clientX - V.drag.x, dy = e.clientY - V.drag.y;
      if (Math.abs(dx) + Math.abs(dy) > 6) { V.moved = true; t.className = 'drag'; }
      if (V.moved) { V.x = V.drag.vx + dx; V.y = V.drag.vy + dy; applyView(false); }
    });
    document.addEventListener('mouseup', function () { if (V.drag) { V.drag = null; t.className = ''; setTimeout(function () { V.moved = false; }, 0); } });
    t.addEventListener('wheel', function (e) {
      e.preventDefault(); var r = t.getBoundingClientRect(), mx = e.clientX - r.left, my = e.clientY - r.top;
      var nz = Math.max(0.3, Math.min(1.6, V.z * (e.deltaY < 0 ? 1.12 : 1 / 1.12)));
      V.x = mx - (mx - V.x) * nz / V.z; V.y = my - (my - V.y) * nz / V.z; V.z = nz; applyView(false);
    });
  }

  function toast(m) { var t = $('toast'); t.textContent = m; t.className = 'on'; if (S.toastT) clearTimeout(S.toastT); S.toastT = setTimeout(function () { t.className = ''; }, 3200); }

  function learn() {
    var n = node(S.sel); if (!n) return;
    if (!S.st.learnMode) { sound('error'); toast('Talk to Lumi to learn a skill.'); return; }
    if (n.state !== 'learnable') { sound('error'); toast(n.state === 'learned' ? n.name + ' is already learned.' : n.state === 'reachable' ? 'No free skill points.' : n.name + ': ' + (n.why || 'locked') + '.'); if (n.state === 'locked') call('dis_skills_action', { op: 'learn', id: n.id }); return; }
    call('dis_skills_action', { op: 'learn', id: n.id });
  }

  // ---- directional navigation between nodes
  function move(dx, dy) {
    var p = S.pos[S.sel]; if (!p) return;
    var best = null, bs = 1e9;
    S.st.nodes.forEach(function (n) {
      if (n.id === S.sel) return;
      var q = S.pos[n.id]; if (!q) return;
      var vx = q.x - p.x, vy = q.y - p.y, d = Math.sqrt(vx * vx + vy * vy); if (d < 1) return;
      var cos = (vx * dx + vy * dy) / d; if (cos < 0.35) return;
      var sc = d * (1 + 2.2 * (1 - cos));
      if (sc < bs) { bs = sc; best = n.id; }
    });
    if (best) { S.sel = best; sound('select'); render(); centerOn(best, true); }
  }
  function act(a) {
    if (a === 'up') move(0, -1); else if (a === 'down') move(0, 1); else if (a === 'left') move(-1, 0); else if (a === 'right') move(1, 0);
    else if (a === 'accept') learn();
    else if (a === 'back' || a === 'close') call('dis_skills_close', {});
  }

  window.DIS = window.DIS || {};
  window.DIS.receive = function (type, p) {
    if (type === 'skills.init' || type === 'skills.state') {
      S.st = p; if (p.input && p.input.device) S.device = p.input.device;
      if (!node(S.sel)) S.sel = 'lumis_blessing';
      if (type === 'skills.init') { var first = null; (p.nodes || []).forEach(function (n) { if (!first && n.state === 'learnable') first = n.id; }); if (first) S.sel = first; }
      document.body.className = ''; render();
      if (type === 'skills.init') { fitZoom(); centerOn(S.sel, false); }
    } else if (type === 'skills.result') {
      S.st = p.state || S.st; render(); if (p.message) toast(p.message);
    } else if (type === 'skills.close') { S.held = {}; }
  };
  window.DIS.input = function (a, pressed, device) {
    if (device && device !== S.device) { S.device = device; render(); }
    if (!pressed) { if (S.held[a]) { clearTimeout(S.held[a]); clearInterval(S.held[a]); delete S.held[a]; } return; }
    act(a);
    if (a === 'up' || a === 'down' || a === 'left' || a === 'right') {
      if (S.held[a]) { clearTimeout(S.held[a]); clearInterval(S.held[a]); }
      S.held[a] = setTimeout(function () { S.held[a] = setInterval(function () { act(a); }, REPEAT_RATE); }, REPEAT_DELAY);
    }
  };
  initPan();
  $('btnClose').addEventListener('click', function () { call('dis_skills_close', {}); });
  document.addEventListener('contextmenu', function (e) { e.preventDefault(); call('dis_skills_close', {}); });
  call('dis_skills_ready', {});
})();
