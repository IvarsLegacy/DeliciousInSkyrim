/* Delicious in Skyrim - Prisma cooking menu (09_Prisma_Kochmenue_UI.md).
 * The DLL is the only truth for stocks and rolls. This page shows the cookbook, collects the choice of
 * ingredient, star and quantity per slot and asks the DLL for previews and for the actual cooking.
 * C++ -> JS: DIS.receive(type, payload) and DIS.input(action, pressed, device)
 * JS -> C++: dis_ready, dis_preview, dis_cook, dis_collectAging, dis_savePrefs, dis_sound, dis_close, dis_log
 * Plain ES5/ES2015 on purpose (Ultralight). All visible texts are English. */
(function () {
  'use strict';
  // 14.12.2026 shared cellar casks: pickles, mead, beer and wine; cheese ripens on its shelf and needs no cask
  var CASK = { cellar: 'aging', pickling_barrel: 'aging', mead_keg: 'aging', brew_kettle: 'aging' };
  var CASKNAME = { aging: 'casks' };
  function caskInfo(station) { var p = CASK[station], c = p && S.limits.casks && S.limits.casks[p]; return c ? { pool: p, used: c.used || 0, slots: c.slots, name: CASKNAME[p] } : null; }

  var STAR = '★';
  var REPEAT_DELAY = 260, REPEAT_RATE = 55, DOUBLE_PRESS_MS = 1600, PREVIEW_DEBOUNCE = 100, FADE_MIN_MS = 900;

  // ------------------------------------------------------------------------------------------ state
  var S = {
    open: false, device: 'kbm', station: '', stationName: 'Kitchen',
    items: {}, groups: {}, stock: {}, dishStock: {}, spoil: {}, dishSpoil: {}, dishes: [], dishById: {}, tiers: [], categories: [], stations: [],
    player: {}, limits: {}, kitchen: {}, aging: [],
    prefs: { lastTier: 1, lastCategory: 'all', sort: 'level', onlyCookable: false, distribution: 'even', lastDish: '' },
    screen: 'book', overlay: null,
    book: { col: 1, tierIdx: 0, dishIdx: 0, tab: 'all', agingIdx: 0 },
    recipe: null, picker: null, result: null,
    reqId: 0, previewTimer: null, cooking: null, autofill: { t: 0, mode: '' }
  };

  // ------------------------------------------------------------------------------------------ helpers
  function $(id) { return document.getElementById(id); }
  function esc(s) { return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) { return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]; }); }
  function call(name, obj) {
    var f = window[name];
    if (typeof f === 'function') { try { f(JSON.stringify(obj || {})); } catch (e) { /* ignore */ } }
  }
  function sound(id) { call('dis_sound', { v: 1, id: id }); }
  function log(msg) { call('dis_log', { msg: String(msg) }); }
  function itemName(id) { var it = S.items[id]; if (it) return it.name; var d = S.dishById[id]; return d ? d.name : id; }
  function spoilTxt(sp) { if (!sp || sp.length < 2) return ''; var h = sp[0]; return h < 1 ? 'spoils within the hour' : h < 48 ? 'spoils in ' + Math.round(h) + ' h' : 'spoils in ' + Math.round(h / 24) + ' days'; }   // 15.12.2026 spoilage
  function stockRow(id) { var r = S.stock[id]; return r ? r : [0, 0, 0, 0, 0]; }
  function total(arr) { var t = 0; for (var i = 0; i < arr.length; i++) t += arr[i] || 0; return t; }
  function clamp(v, a, b) { return v < a ? a : (v > b ? b : v); }
  function pips(n, max) { max = max || 5; var s = ''; for (var i = 1; i <= max; i++) s += i <= n ? STAR : '<span class="e">' + STAR + '</span>'; return '<span class="pips">' + s + '</span>'; }
  function dots(n) { var s = ''; for (var i = 1; i <= 5; i++) s += i <= n ? '●' : '○'; return s; }
  function mins(m) { m = Math.round(m); if (m < 60) return m + ' min'; var h = Math.floor(m / 60), r = m % 60; return h + ' h' + (r ? ' ' + r + ' min' : ''); }
  function prettyGroup(g) { var s = g.replace(/_/g, ' '); return s.charAt(0).toUpperCase() + s.slice(1); }
  // 27.12.2026 Codex icons (stations, categories, ingredients) in icons/<kind>/<id>.png; a missing file hides itself
  function ico(kind, id, cls) { return id ? '<img class="ico' + (cls ? ' ' + cls : '') + '" src="icons/' + kind + '/' + esc(id) + '.png" alt="" onerror="this.style.display=\'none\'">' : ''; }
  function isCat(id) { return S.categories.some(function (c) { return c.id === id; }); }
  function slotIcon(def) { var o = def && def.options && def.options[0]; return o && S.items[o] ? ico('ingredients', o) : ''; }
  function tierRoman(t) { return ['', 'I', 'II', 'III', 'IV', 'V', 'VI'][t] || String(t); }

  function slotLabel(def) {
    var raw = def.accepts || [];
    if (def.options && def.options.length === 1 && raw.length === 1 && raw[0].charAt(0) !== '@') return itemName(def.options[0]);
    var parts = raw.map(function (a) { return a.charAt(0) === '@' ? prettyGroup(a.slice(1)) + ' (any)' : itemName(a); });
    return parts.join(' / ');
  }

  function toast(msg, info) {
    var t = $('toast');
    t.textContent = msg;
    t.className = 'show' + (info ? ' info' : '');
    clearTimeout(toast.timer);
    toast.timer = setTimeout(function () { t.className = ''; }, 3800);
  }

  // ------------------------------------------------------------------------------------------ cookbook data
  function tabs() {
    var t = [{ id: 'all', name: 'All' }];
    S.categories.forEach(function (c) { t.push({ id: c.id, name: c.name }); });
    if (S.station) t.push({ id: 'allstations', name: 'All stations' });
    t.push({ id: 'aging', name: 'Running' + (S.aging.length ? ' (' + S.aging.length + ')' : '') });
    if (S.station === 'hearth') t.push({ id: 'cookplan', name: "Cook's plan" });   // 14.12.2026 user: the cook's plan lives at the stove
    return t;
  }

  function currentTier() { var t = S.tiers[S.book.tierIdx]; return t ? t.tier : 0; }

  // 14.12.2026 (user): quick filter chips (course and main ingredient), "can cook now" / "missing something" / all, all levels at once
  var SHOWS = [{ id: 'all', name: 'all recipes' }, { id: 'cookable', name: 'can cook now' }, { id: 'missing', name: 'missing something' }];
  var CHIPS = [{ id: 'all', name: 'All' }, { id: 'starter', name: 'Starters' }, { id: 'main', name: 'Mains' }, { id: 'dessert', name: 'Desserts' }, { id: 'drink', name: 'Drinks' },
    { id: 'meat', name: 'Meat' }, { id: 'boar', name: 'Boar' }, { id: 'fish', name: 'Fish' }, { id: 'veg', name: 'Vegetables' }, { id: 'fruit', name: 'Fruit' }, { id: 'dairy', name: 'Eggs & dairy' }];
  var CHIP_CATS = { meat: ['meat', 'poultry'], fish: ['fish', 'seafood'], veg: ['vegetable', 'legume', 'mushroom'], fruit: ['fruit'], dairy: ['egg', 'dairy'] };
  function dishItems(d) {
    if (d._items) return d._items;
    var out = [];
    (d.slots || []).forEach(function (s) { (s.options || []).forEach(function (o) { out.push(o); (S.groups[o] || []).forEach(function (g) { out.push(g); }); }); });
    d._items = out;
    return out;
  }
  function chipMatch(d, c) {
    if (!c || c === 'all') return true;
    if (c === 'starter' || c === 'main' || c === 'dessert' || c === 'drink') return (d.courseType || 'main') === c;
    var ids = dishItems(d);
    if (c === 'boar') return ids.some(function (id) { return id.indexOf('boar') >= 0; });
    var cats = CHIP_CATS[c] || [];
    return ids.some(function (id) { var it = S.items[id]; return it && cats.indexOf(it.category) >= 0; });
  }
  function cycleChip(d) {
    var i = 0;
    for (var k = 0; k < CHIPS.length; k++) if (CHIPS[k].id === S.prefs.chip) i = k;
    S.prefs.chip = CHIPS[(i + d + CHIPS.length) % CHIPS.length].id;
    S.book.dishIdx = 0; savePrefs(); sound('select'); render();
  }
  function priceLine(d) {
    if (!d.prices) return Math.round(d.basePriceGold) + ' gold (3' + STAR + ')';
    var o = []; for (var i = 0; i < d.prices.length; i++) o.push((i + 1) + STAR + ' ' + Math.round(d.prices[i]));
    return o.join(' · ') + ' gold';
  }

  function bookDishes() {
    var tier = currentTier(), tab = S.book.tab;
    var list = S.dishes.filter(function (d) {
      if (tier && d.tier !== tier) return false;
      if (!chipMatch(d, S.prefs.chip)) return false;
      if (tab === 'allstations') return true;
      if (S.station && d.station !== S.station) return false;
      if (tab !== 'all' && tab !== 'aging' && d.category !== tab) return false;
      var can = !d.locked && d.maxCookable > 0;
      if (S.prefs.show === 'cookable' && !can) return false;
      if (S.prefs.show === 'missing' && can) return false;
      return true;
    });
    var sort = S.prefs.sort;
    list.sort(function (a, b) {
      if (sort === 'name') return a.name < b.name ? -1 : (a.name > b.name ? 1 : 0);
      if (sort === 'stock') return (b.maxCookable - a.maxCookable) || (a.minCookingLevel - b.minCookingLevel);
      return (a.minCookingLevel - b.minCookingLevel) || (a.name < b.name ? -1 : 1);
    });
    return list;
  }

  function tierLockText(t) {
    if (t.unlocked) return '';
    return 'Lv ' + t.minLevel;
  }

  // per-star stock of all options of a slot together (group slots show the sum)
  function slotStock(def) {
    var sum = [0, 0, 0, 0, 0];
    (def.options || []).forEach(function (id) { var r = stockRow(id); for (var i = 0; i < 5; i++) sum[i] += r[i]; });
    return sum;
  }

  function starsLine(row) {
    var s = '';
    for (var i = 0; i < 5; i++) if (row[i] > 0) s += '<i>' + STAR + (i + 1) + ' <b>' + row[i] + '</b></i>';
    return s || '<i class="bad">none</i>';
  }

  // ------------------------------------------------------------------------------------------ recipe model
  function newRecipe(dish) {
    var r = { dish: dish, quantity: 1, distribution: S.prefs.distribution || 'even', focus: 0, slots: [], preview: null, pending: 0 };
    dish.slots.forEach(function (def) {
      var s = { def: def, item: null, primary: 3, alloc: {}, manual: false };
      if (!def.optional) {
        var best = null, bestT = -1;
        def.options.forEach(function (id) { var t = total(stockRow(id)); if (t > bestT) { best = id; bestT = t; } });
        s.item = best;
        var row = stockRow(best), m = -1;
        for (var i = 0; i < 5; i++) if (row[i] > m) { m = row[i]; s.primary = i + 1; }
        if (m <= 0) s.primary = 3;
      }
      r.slots.push(s);
    });
    return r;
  }

  function need(s) { return s.def.qty * S.recipe.quantity; }

  // units of item/star already taken by the slots before index k
  function usedBefore(k, item, star) {
    var u = 0;
    for (var i = 0; i < S.recipe.slots.length; i++) {
      if (i === k) continue;
      var o = S.recipe.slots[i];
      if (o.item === item && o.alloc[star]) {
        if (i < k || o.manual) u += o.alloc[star];
      }
    }
    return u;
  }

  function avail(k, item, star) { return Math.max(0, stockRow(item)[star - 1] - usedBefore(k, item, star)); }

  // fill from the chosen star, then the next lower stars, then the next higher stars (design rule)
  function autoAlloc(k) {
    var s = S.recipe.slots[k];
    s.alloc = {};
    if (!s.item) return;
    var left = need(s), order = [s.primary];
    for (var d = s.primary - 1; d >= 1; d--) order.push(d);
    for (var u = s.primary + 1; u <= 5; u++) order.push(u);
    order.forEach(function (st) {
      if (left <= 0) return;
      var take = Math.min(left, avail(k, s.item, st));
      if (take > 0) { s.alloc[st] = take; left -= take; }
    });
  }

  function reallocAll() {
    S.recipe.slots.forEach(function (s, k) {
      if (s.manual && allocSum(s) !== need(s)) s.manual = false;
      if (!s.manual) autoAlloc(k);
    });
  }

  function allocSum(s) { var t = 0; for (var k in s.alloc) t += s.alloc[k]; return t; }

  function allocText(s) {
    var parts = [];
    for (var st = 5; st >= 1; st--) if (s.alloc[st]) parts.push(STAR + st + ' ×' + s.alloc[st]);
    var t = parts.join(' + ');
    if (parts.length > 1) t += '  <span class="dim">(mixed)</span>';
    var miss = need(s) - allocSum(s);
    if (miss > 0) t += ' <span class="bad">missing ' + miss + '</span>';
    return t || '<span class="bad">nothing in stock</span>';
  }

  // how many batches the chosen items allow (stars are flexible), capped by batchMax and free room
  function maxQuantity() {
    var r = S.recipe, d = r.dish, best = S.limits.batchMax || 5;
    for (var q = best; q >= 1; q--) {
      var needBy = {}, ok = true;
      r.slots.forEach(function (s) { if (s.item) needBy[s.item] = (needBy[s.item] || 0) + s.def.qty * q; else if (!s.def.optional) ok = false; });
      for (var id in needBy) if (total(stockRow(id)) < needBy[id]) ok = false;
      if (ok) {
        if (d.agingHours <= 0 && d.outputIsDish && d.outputQty * q > (S.limits.dishFree || 0)) continue;
        return q;
      }
    }
    return 0;
  }

  function buildRequest() {
    var r = S.recipe;
    return {
      v: 1, requestId: ++S.reqId, dishId: r.dish.id, quantity: r.quantity, distribution: r.distribution,
      slots: r.slots.map(function (s, k) { return { slot: s.def.slot, item: s.item, allocation: s.item ? s.alloc : {} }; })
    };
  }

  function requestPreview() {
    if (!S.recipe) return;
    clearTimeout(S.previewTimer);
    S.previewTimer = setTimeout(function () {
      var req = buildRequest();
      S.recipe.pending = req.requestId;
      call('dis_preview', req);
    }, PREVIEW_DEBOUNCE);
  }

  function changed() { reallocAll(); requestPreview(); render(); }

  // auto-fill: best = highest stars (incl. optional slots), cheapest = lowest stars, optional slots empty
  function autofill(mode) {
    var r = S.recipe, work = {};
    function row(id) { if (!work[id]) work[id] = stockRow(id).slice(); return work[id]; }
    r.slots.forEach(function (s) {
      var n = s.def.qty * r.quantity, pick = null, pickScore = null, pickAlloc = null;
      if (mode === 'cheap' && s.def.optional) { s.item = null; s.alloc = {}; s.manual = false; return; }
      s.def.options.forEach(function (id) {
        var w = row(id), left = n, a = {}, sum = 0;
        var order = mode === 'best' ? [5, 4, 3, 2, 1] : [1, 2, 3, 4, 5];
        order.forEach(function (st) { var t = Math.min(left, w[st - 1]); if (t > 0) { a[st] = t; left -= t; sum += t * st; } });
        if (left > 0) return;
        var avg = sum / n, val = (S.items[id] && S.items[id].value) || 0;
        var score = mode === 'best' ? avg * 1000 - val : -avg * 1000 - val;
        if (pickScore === null || score > pickScore) { pick = id; pickScore = score; pickAlloc = a; }
      });
      if (pick) {
        s.item = pick; s.alloc = pickAlloc; s.manual = true;
        var top = 0; for (var st in pickAlloc) top = Math.max(top, +st);
        s.primary = mode === 'best' ? top : (function () { var lo = 5; for (var x in pickAlloc) lo = Math.min(lo, +x); return lo; })();
        var w = row(pick); for (var k in pickAlloc) w[k - 1] -= pickAlloc[k];
      } else if (s.def.optional) {
        s.item = null; s.alloc = {}; s.manual = false;
      } else {
        s.manual = false;  // not enough of any option: keep the item with the most stock, partially filled
      }
    });
    reallocAll();
    requestPreview();
    render();
    toast(mode === 'best' ? 'Auto-fill: best stars' : 'Auto-fill: cheapest stars', true);
  }

  function autofillPress() {
    var now = Date.now();
    var mode = (now - S.autofill.t < DOUBLE_PRESS_MS && S.autofill.mode === 'best') ? 'cheap' : 'best';
    S.autofill = { t: now, mode: mode };
    return mode;
  }

  // ------------------------------------------------------------------------------------------ rendering
  function render() {
    if (!S.open) return;
    renderHeader();
    if (S.screen === 'book') renderBook(); else renderRecipe();
    renderOverlay();
    renderFooter();
  }

  function renderHeader() {
    var p = S.player || {};
    var title = S.screen === 'recipe' && S.recipe ? S.recipe.dish.name : (S.stationName || 'Kitchen');
    $('title').innerHTML = (S.screen === 'recipe' && S.recipe ? ico('categories', S.recipe.dish.category) : ico('stations', S.station)) + esc(title);
    var pct = p.xpToNext > 0 ? Math.round(100 * p.xp / p.xpToNext) : 100;
    $('level').innerHTML = 'Cooking Level <b class="st">' + (p.cookingLevel || 1) + '</b><div class="bar"><div style="width:' + pct + '%"></div></div>' +
      (p.xpToNext > 0 ? Math.floor(p.xp) + ' / ' + Math.round(p.xpToNext) + ' XP' : 'max level');
    $('money').innerHTML = '<b>' + (p.gold || 0) + '</b> gold &nbsp; <b>' + (p.reputation || 0) + '</b> reputation &nbsp; <span class="dim">' + esc(p.renownName || '') + '</span>';
  }

  function renderBook() {
    var b = S.book, html = '';
    // tiers
    html += '<div class="col' + (b.col === 0 ? '' : ' inactive') + '" style="flex:0 0 17vw"><div class="colhead">Cooking Level</div><div class="list" id="tierList">';
    S.tiers.forEach(function (t, i) {
      var cls = (b.col === 0 && i === b.tierIdx) || (b.col !== 0 && i === b.tierIdx) ? ' sel' : '';
      html += '<div class="row' + cls + (t.unlocked ? '' : ' off') + '" data-tier="' + i + '"><span class="grow">' + tierRoman(t.tier) + '&nbsp; ' + esc(t.name) + '</span>' +
        (t.unlocked ? '' : '<span class="meta lock">🔒 ' + tierLockText(t) + '</span>') + '</div>';
    });
    html += '</div></div>';
    // dishes / aging
    var tb = tabs();
    html += '<div class="col' + (b.col === 1 ? '' : ' inactive') + '" style="flex:1 1 34vw"><div id="tabs">';
    tb.forEach(function (t) { html += '<div class="tab' + (t.id === b.tab ? ' sel' : '') + '" data-tab="' + t.id + '">' + (isCat(t.id) ? ico('categories', t.id) : '') + esc(t.name) + '</div>'; });
    html += '</div>';
    if (b.tab === 'cookplan') {
      html += '<div class="list" id="dishList"><div class="row' + (b.col === 1 ? ' sel' : '') + '" data-cookplan="1"><span class="grow">Set the cook\'s plan</span><span class="meta">portions and star limit</span></div></div></div>';
      html += '<div class="col" style="flex:0 0 27vw"><div class="detail scroll" id="detail"><h2>Cook\'s plan</h2><div class="sub">How many portions of every dish on the menu card the hired cook keeps ready, and up to which ingredient stars - so your best ingredients stay for your own cooking.</div></div></div>';
      $('main').innerHTML = html;
      bindBook();
      on('[data-cookplan]', 'click', function () { call('dis_cookplan', {}); });
      return;
    }
    if (b.tab === 'aging') {
      html += '<div class="list" id="dishList">';
      var ci = caskInfo(S.station);
      if (ci) html += '<div class="row off"><span class="grow">' + ci.name.charAt(0).toUpperCase() + ci.name.slice(1) + ' in the cellar: ' + ci.used + ' / ' + ci.slots + ' in use' + (ci.used >= ci.slots ? ' - collect a finished batch or buy more' : '') + '</span></div>';
      if (!S.aging.length) html += '<div class="row off"><span class="grow">Nothing is cooking or aging. Food on the stove and recipes with aging time (cheese, cider, wine...) appear here.</span></div>';
      S.aging.forEach(function (a, i) {
        var ready = a.readyInMinutes <= 0;
        html += '<div class="row' + (i === b.agingIdx && b.col === 1 ? ' sel' : '') + '" data-aging="' + i + '"><span class="grow">' + esc(a.name) + ' ×' + a.qty + ' ' + pips(a.stars) + '</span>' +
          '<span class="meta">' + esc(a.stationName) + ' · ' + (ready ? (a.job && a.station !== S.station && S.station ? '<span class="ok">Ready - pick up at the ' + esc(a.stationName) + '</span>' : '<span class="ok">Ready - collect</span>') : mins(a.readyInMinutes) + ' left') + '</span></div>';
      });
      html += '</div></div>';
      html += '<div class="col" style="flex:0 0 27vw"><div class="detail scroll" id="detail"><h2>Running</h2><div class="sub">Food cooks in the background - do something else meanwhile. Finished food is picked up at its own station (it is taken automatically when you open that station and there is room); the place is free again after pick-up. Aged products are collected the same way.</div></div></div>';
      $('main').innerHTML = html;
      bindBook();
      return;
    }
    if (S.service) html += '<div class="row off"><span class="grow"><span class="lock">Restaurant open</span> - only what open orders still need can be cooked. Prepare stock before opening.</span></div>';
    // 14.12.2026 order tickets (concept 3.4): table, dish, next step; the ones for this station are highlighted, click = jump to the recipe
    if (S.tickets && S.tickets.length) {
      html += '<div id="tickets">';
      S.tickets.forEach(function (t, i) {
        html += '<span class="ticket' + (t.here ? ' here' : '') + (S.pin === i ? ' pin' : '') + '" data-ticket="' + i + '"><b>' + esc(t.table) + '</b> ' + esc(t.dishName) + '<br><small>' + esc(t.step) + '</small></span>';
      });
      html += '</div>';
      // 14.12.2026: say it plainly when nothing of the open orders is for this station
      if (!S.tickets.some(function (t) { return t.here; })) html += '<div class="row off"><span class="grow">Nothing pending at this station - the open orders need other stations (see the tickets).</span></div>';
    } else if (S.service) html += '<div class="row off"><span class="grow">No open orders right now.</span></div>';
    html += '<div id="chips">';
    CHIPS.forEach(function (c) { html += '<span class="chip' + (c.id === (S.prefs.chip || 'all') ? ' sel' : '') + '" data-chip="' + c.id + '">' + esc(c.name) + '</span>'; });
    html += '</div>';
    html += '<div id="filters"><span data-act="filter">Show: <b>' + (SHOWS.filter(function (x) { return x.id === S.prefs.show; })[0] || SHOWS[0]).name + '</b></span><span data-act="sort">Sort: <b>' + S.prefs.sort + '</b></span>' +
      (S.station && b.tab !== 'allstations' ? '<span>Station: <b>' + esc(S.stationName) + '</b>' + (S.stationUse ? ' ' + S.stationUse.used + '/' + S.stationUse.places + ' busy · ' + S.stationUse.batch + ' portions per load' : '') + '</span>' : '') + '</div>';
    html += '<div class="list" id="dishList">';
    var list = bookDishes();
    b.dishIdx = list.length ? clamp(b.dishIdx, 0, list.length - 1) : 0;
    var tier = S.tiers[b.tierIdx];
    if (!list.length) html += '<div class="row off"><span class="grow">' + (tier && !tier.unlocked ? 'Reach Cooking Level ' + tier.minLevel + ' to cook these.' : 'No recipes for this filter.') + '</span></div>';
    list.forEach(function (d, i) {
      var state;
      if (d.locked) state = '<span class="lock">🔒 ' + esc(shortLock(d.lockReason)) + '</span>';
      else if (d.maxCookable > 0) state = '<span class="ok">✓ ×' + d.maxCookable + '</span>';
      else state = '<span class="bad">✗</span>';
      var have = total(S.dishStock[d.id] || (d.outputIsDish ? [] : stockRow(d.outputId)));
      var bon = ticketFor(d.id);
      html += '<div class="row' + (i === b.dishIdx && b.col === 1 ? ' sel' : (i === b.dishIdx ? ' sel' : '')) + (d.locked ? ' off' : '') + (bon ? ' bon' : '') + '" data-dish="' + i + '">' +
        '<span class="grow">' + (bon ? '<span class="bontag">' + esc(bon.table) + '</span> ' : '') + (d.legend ? '<span class="legtag">LEGEND</span> ' : '') + ico('categories', d.category) + esc(d.name) + '</span><span class="meta">' + (have ? have + ' in stock · ' + ((S.dishSpoil[d.id] || S.spoil[d.outputId]) ? spoilTxt(S.dishSpoil[d.id] || S.spoil[d.outputId]) + ' · ' : '') : '') + (currentTier() ? '' : tierRoman(d.tier) + ' · ') + 'Lv' + d.minCookingLevel + '</span><span class="meta" style="min-width:6vw;text-align:right">' + state + '</span></div>';
    });
    html += '</div></div>';
    // detail
    html += '<div class="col" style="flex:0 0 27vw"><div class="detail scroll" id="detail">' + dishDetail(list[b.dishIdx]) + '</div></div>';
    $('main').innerHTML = html;
    bindBook();
    var sel = document.querySelector('#dishList .row.sel');
    if (sel) sel.scrollIntoView({ block: 'nearest' });
  }

  function ticketFor(id) {
    if (!S.tickets) return null;
    for (var i = 0; i < S.tickets.length; i++) if (S.tickets[i].here && S.tickets[i].cookId === id) return S.tickets[i];
    return null;
  }
  // pin a ticket: jump to its recipe in the cookbook (all chips / filters, so it is visible)
  function pinTicket(i) {
    var t = S.tickets && S.tickets[i];
    if (!t) return;
    S.pin = i;
    if (t.here) {
      S.prefs.chip = 'all'; S.prefs.show = 'all'; S.book.tierIdx = 0; S.book.tab = 'all';
      var list = bookDishes();
      for (var j = 0; j < list.length; j++) if (list[j].id === t.cookId) { S.book.dishIdx = j; S.book.col = 1; }
    } else toast(t.table + ' · ' + t.dishName + ': ' + t.step, false);
    sound('select'); render();
  }

  function shortLock(r) {
    if (!r) return '';
    return r.replace('Requires Cooking Level ', 'Lv ').replace('Requires: ', '').replace('Requires the recipe scroll', 'Scroll').replace(/^Legend dish - .*/, 'Legend').replace('Cook at the ', '');
  }

  function dishDetail(d) {
    if (!d) return '<div class="sub">Choose a recipe.</div>';
    var h = '<h2>' + ico('categories', d.category, 'big') + esc(d.name) + '</h2>' + (d.legend ? '<div class="sub legsub">Legend dish - one portion per cooking. The first time you serve it, the whole restaurant remembers it.</div>' : '');
    h += '<div class="sub">' + STAR + ' Tier ' + tierRoman(d.tier) + ' · Difficulty ' + dots(d.difficulty) + ' · ' + ico('stations', d.station) + esc(d.stationName) + '</div>';
    h += '<div class="sub">Makes ' + d.outputQty + (d.outputIsDish ? ' portion' + (d.outputQty > 1 ? 's' : '') : ' × ' + esc(itemName(d.outputId))) + ' · ' + mins(d.cookMinutes) +
      (d.agingHours > 0 ? ' · ages ' + Math.round(d.agingHours) + ' h' : '') + '</div>';
    if (d.sellable) h += '<div class="sub">' + esc({ starter: 'Starter', main: 'Main course', dessert: 'Dessert', drink: 'Drink' }[d.courseType || 'main'] || 'Main course') + ' · sells ' + priceLine(d) + ' · ' + d.baseReputation + ' rep (3' + STAR + ')</div>';
    if (d.locked) h += '<div class="sub lock">🔒 ' + esc(d.lockReason) + '</div>';
    h += '<hr>';
    var opt = [];
    d.slots.forEach(function (s) {
      if (s.optional) { opt.push(slotLabel(s)); return; }
      h += '<div class="ing"><span class="n">' + slotIcon(s) + s.qty + '× ' + esc(slotLabel(s)) + '</span><span class="stars">' + starsLine(slotStock(s)) + '</span></div>';
    });
    if (opt.length) h += '<div class="ing dim">opt. ' + esc(opt.join(', ')) + '</div>';
    return h;
  }

  function renderRecipe() {
    var r = S.recipe, d = r.dish, html = '';
    var rows = recipeRows();
    r.focus = clamp(r.focus, 0, rows.length - 1);
    html += '<div class="col" style="flex:1 1 52vw"><div class="colhead">' + esc(STAR + ' Tier ' + tierRoman(d.tier) + ' · Difficulty ' + d.difficulty + ' · ' + d.stationName) +
      ' · Ingredients for ' + r.quantity + ' batch' + (r.quantity > 1 ? 'es' : '') + '</div><div class="list" id="slotList">';
    r.slots.forEach(function (s, k) {
      var sel = rows[r.focus] === 'slot' + k;
      var row = s.item ? stockRow(s.item) : [0, 0, 0, 0, 0];
      var name = s.item ? itemName(s.item) : 'none';
      var label = slotLabel(s.def);
      var multi = s.def.options.length > 1;
      html += '<div class="slot' + (sel ? ' sel' : '') + '" data-slot="' + k + '"><div class="top">' +
        '<span class="name">' + (s.def.optional ? '<span class="dim">opt.</span> ' : '') + (s.item ? ico('ingredients', s.item) : slotIcon(s.def)) + esc(multi ? label + '  ▾ ' + name : name) + '</span>' +
        '<span class="role">' + (s.def.role === 'main' ? 'main' : s.def.role === 'seasoning' ? 'seasoning' : '') + '</span>' +
        '<span class="meta">need ' + need(s) + '</span></div>';
      if (s.item) {
        html += '<div class="cells">';
        for (var st = 1; st <= 5; st++) {
          var c = 'cell' + (row[st - 1] > 0 ? ' has' : '') + (st === s.primary ? ' prim' : '') + (s.alloc[st] ? ' used' : '');
          html += '<div class="' + c + '" data-slot="' + k + '" data-star="' + st + '">' + STAR + st + ' ' + row[st - 1] + '</div>';
        }
        html += '</div><div class="using">using: ' + allocText(s) + '</div>';
      } else if (s.def.optional) {
        html += '<div class="using dim">empty - adds +0.15 quality when filled</div>';
      }
      html += '</div>';
    });
    html += '<div class="facts">' + (S.device === 'gamepad' ? '<b>X</b> auto-fill best · <b>X×2</b> cheapest' : '<b>F</b> auto-fill best · <b>F×2</b> cheapest') +
      ' &nbsp; <span class="hbtn" data-act="fillbest">Best</span> <span class="hbtn" data-act="fillcheap">Cheapest</span></div>';
    html += '</div></div>';

    // right column
    var p = r.preview, maxQ = maxQuantity();
    html += '<div class="col" style="flex:0 0 27vw"><div class="scroll" style="flex:1">';
    html += '<div class="ctl' + (rows[r.focus] === 'qty' ? ' sel' : '') + '" data-row="qty"><span class="lbl">Quantity</span><span class="arrow" data-act="qminus">◀</span><span class="qty">' + r.quantity +
      '</span><span class="arrow" data-act="qplus">▶</span><span class="dim">(max ' + Math.max(1, maxQ) + ')</span></div>';
    html += '<div class="facts">= ' + (d.outputQty * r.quantity) + (d.outputIsDish ? ' portions' : ' × ' + esc(itemName(d.outputId))) + '</div>';
    html += '<div class="ctl' + (rows[r.focus] === 'dist' ? ' sel' : '') + '" data-row="dist"><span class="lbl">Mixed stars</span><span>' + (r.distribution === 'best' ? 'Best first' : 'Even') + '</span></div>';
    html += '<div class="colhead">Expected quality</div><div class="facts">';
    var dist = previewDistribution(p);
    for (var i = 0; i < 5; i++) {
      var pc = Math.round(dist[i] * 100);
      html += '<div class="distrow"><span class="lab">' + STAR + (i + 1) + '</span><div class="bar"><div class="fill" style="width:' + pc + '%"></div></div><span class="pc">' + pc + '%</span></div>';
    }
    html += '</div>';
    if (p) {
      html += '<div class="facts">Fail chance ' + Math.round((p.failChance || 0) * 100) + '% · quality ' + (p.mu || 0).toFixed(2) + (p.cap ? ' (cap ' + STAR + p.cap + ')' : '') + '<br>' +
        'XP ≈ ' + (p.xpEstimate || 0) + ' · ' + mins(p.gameMinutes || 0) + (d.sellable ? ' · ≈' + (p.repEstimate || 0) + ' rep/portion' : '') +
        (d.agingHours > 0 ? '<br>Then ages ' + Math.round(d.agingHours) + ' h' + (caskInfo(d.station) ? ' in the ' + caskInfo(d.station).name + ' (' + caskInfo(d.station).used + ' / ' + caskInfo(d.station).slots + ' in use)' : '') : '') + '</div>';
    }
    var valid = p && p.valid && p.requestId === r.pending;
    html += '</div><div id="cookbtn" class="' + (rows[r.focus] === 'cook' ? 'sel' : '') + (valid ? '' : ' dis') + '" data-row="cook">COOK</div>';
    if (p && p.errors && p.errors.length) html += '<div class="errors">' + p.errors.map(esc).join('<br>') + '</div>';
    html += '</div>';
    $('main').innerHTML = html;
    bindRecipe();
    var sel = document.querySelector('#slotList .slot.sel');
    if (sel) sel.scrollIntoView({ block: 'nearest' });
  }

  // star distribution of a preview. Uses the DLL's array; if it is missing or empty (seen in game: bars stayed at 0 %
  // although the preview was valid) it is rebuilt from the per-batch mu/cap with the same formula as the DLL.
  function normalDist(mu, sigma, cap) {
    var p = [0, 0, 0, 0, 0], sum = 0;
    cap = clamp(cap || 5, 1, 5); sigma = Math.max(0.05, sigma || 0.55);
    for (var s = 1; s <= cap; s++) { var d = s - mu; p[s - 1] = Math.exp(-(d * d) / (2 * sigma * sigma)); sum += p[s - 1]; }
    if (sum <= 0) { p[mu >= cap ? cap - 1 : 0] = 1; return p; }
    for (var k = 0; k < 5; k++) p[k] /= sum;
    return p;
  }
  function previewDistribution(p) {
    var zero = [0, 0, 0, 0, 0];
    if (!p) return zero;
    var d = p.distribution, sum = 0, out = [];
    if (d && typeof d === 'object') for (var i = 0; i < 5; i++) { var v = +d[i] || 0; out.push(v); sum += v; }
    if (sum > 0.001) return out;
    if (!p.valid) return zero;
    var batches = p.perBatch && p.perBatch.length ? p.perBatch : [{ mu: p.mu, cap: p.cap }], acc = [0, 0, 0, 0, 0];
    batches.forEach(function (b) { var q = normalDist(+b.mu || 0, p.sigma, b.cap || p.cap); for (var k = 0; k < 5; k++) acc[k] += q[k] / batches.length; });
    if (!previewDistribution.logged) { previewDistribution.logged = true; log('preview distribution missing - rebuilt from mu ' + p.mu + ' (raw: ' + JSON.stringify(d) + ')'); }
    return acc;
  }

  function recipeRows() {
    var rows = S.recipe.slots.map(function (s, k) { return 'slot' + k; });
    rows.push('qty', 'dist', 'cook');
    return rows;
  }

  function renderFooter() {
    var g = S.device === 'gamepad', f = '';
    function k(key, text) { f += '<span><b>' + key + '</b> ' + text + '</span>'; }
    if (S.overlay === 'picker') {
      if (g) { k('A', 'choose / confirm'); k('B', 'cancel'); k('X', 'best (×2 cheapest)'); k('LS', 'move'); }
      else { k('Enter', 'choose / confirm'); k('Ins', 'cancel'); k('F', 'best (×2 cheapest)'); k('1-5', 'star'); }
    } else if (S.screen === 'book') {
      if (g) { k('LS ↑↓', S.book.col === 1 ? 'recipes' : 'Cooking Level'); k('LS ◀▶', S.book.col === 1 ? 'to the levels' : 'to the recipes'); k('A', 'open'); k('B', S.book.col === 1 ? 'levels' : 'close'); k('RS ◀▶', 'category'); k('X', 'quick filter'); k('LS click', 'show: all / can cook / missing'); k('RS click', 'sort'); k('View', 'help'); }
      else { k('Enter', 'open'); k('Ins', 'back'); k('Esc', 'close'); k('Q / E', 'category'); k('F', 'quick filter'); k('H', 'help'); }
    } else {
      if (g) { k('A', 'choose / cook'); k('B', 'back'); k('LS ◀▶', 'star / value'); k('X', 'auto-fill'); k('View', 'help'); }
      else { k('Enter', 'choose'); k('← → / 1-5', 'star'); k('+ / -', 'quantity'); k('F', 'auto-fill'); k('C', 'cook'); k('Ins', 'back'); k('Esc', 'close'); }
    }
    $('footer').innerHTML = f;
  }

  // ------------------------------------------------------------------------------------------ overlays
  function renderOverlay() {
    var o = $('overlay');
    if (!S.overlay) { o.innerHTML = ''; return; }
    if (S.overlay === 'picker') o.innerHTML = '<div class="overlay">' + pickerHtml() + '</div>';
    else if (S.overlay === 'result') o.innerHTML = '<div class="overlay">' + resultHtml() + '</div>';
    else if (S.overlay === 'help') o.innerHTML = '<div class="overlay">' + helpHtml() + '</div>';
    bindOverlay();
    var sel = document.querySelector('.box .sel');
    if (sel) sel.scrollIntoView({ block: 'nearest' });
  }

  function pickerRows() {
    var pk = S.picker, s = S.recipe.slots[pk.slot], rows = [];
    if (s.def.optional) rows.push({ kind: 'none' });
    s.def.options.forEach(function (id) { rows.push({ kind: 'item', id: id }); });
    if (s.item) for (var st = 5; st >= 1; st--) if (stockRow(s.item)[st - 1] > 0 || s.alloc[st]) rows.push({ kind: 'alloc', star: st });
    return rows;
  }

  function pickerHtml() {
    var pk = S.picker, s = S.recipe.slots[pk.slot], rows = pickerRows();
    pk.row = clamp(pk.row, 0, rows.length - 1);
    var h = '<div class="box"><h3>' + esc(slotLabel(s.def)) + ' · need ' + need(s) + '</h3><div class="body">';
    h += '<div class="grid head"><span>Item</span>';
    for (var st = 1; st <= 5; st++) h += '<span class="c">' + STAR + st + '</span>';
    h += '<span class="t">total</span></div>';
    var allocStarted = false;
    rows.forEach(function (r, i) {
      var sel = i === pk.row;
      if (r.kind === 'none') {
        h += '<div class="grid' + (sel ? ' sel' : '') + '" data-prow="' + i + '"><span>' + (s.item ? '' : '▸ ') + 'None (leave empty)</span><span></span><span></span><span></span><span></span><span></span><span></span></div>';
      } else if (r.kind === 'item') {
        var row = stockRow(r.id);
        h += '<div class="grid' + (sel ? ' sel' : '') + '" data-prow="' + i + '"><span>' + (s.item === r.id ? '▸ ' : '') + ico('ingredients', r.id) + esc(itemName(r.id)) + '</span>';
        for (var c = 1; c <= 5; c++) {
          var a = avail(pk.slot, r.id, c), cls = 'c' + (row[c - 1] ? '' : ' z') + (sel && pk.col === c ? ' cur' : '') + (s.item === r.id && s.alloc[c] ? ' chosen' : '');
          h += '<span class="' + cls + '" data-prow="' + i + '" data-pcol="' + c + '">' + (row[c - 1] ? (a < row[c - 1] ? a + '/' + row[c - 1] : row[c - 1]) : '–') + '</span>';
        }
        h += '<span class="t">' + total(row) + '</span></div>';
      } else {
        if (!allocStarted) { h += '<div class="colhead">Allocation of ' + esc(itemName(s.item)) + '</div>'; allocStarted = true; }
        var have = avail(pk.slot, s.item, r.star);
        h += '<div class="allocrow' + (sel ? ' sel' : '') + '" data-prow="' + i + '"><span style="width:3vw">' + STAR + r.star + '</span><span class="arrow" data-adec="' + r.star + '">◀</span><span class="qty">' + (s.alloc[r.star] || 0) +
          '</span><span class="arrow" data-ainc="' + r.star + '">▶</span><span class="have">of ' + have + '</span></div>';
      }
    });
    var sum = allocSum(s), n = need(s);
    h += '</div><div class="foot"><span>' + (s.item ? sum + ' / ' + n + ' ' + (sum === n ? '<span class="ok">✓</span>' : '<span class="bad">✗</span>') : 'empty') + '</span>';
    h += S.device === 'gamepad' ? '<span><b>A</b> choose / confirm</span><span><b>B</b> cancel</span><span><b>X</b> best · <b>X×2</b> cheapest</span>'
      : '<span><b>Enter</b> choose / confirm</span><span><b>Ins</b> cancel</span><span><b>F</b> best · <b>F×2</b> cheapest</span>';
    h += '<span class="hbtn" data-act="pconfirm">Confirm</span><span class="hbtn" data-act="pcancel">Cancel</span></div></div>';
    return h;
  }

  function resultHtml() {
    var r = S.result, h = '<div class="box result"><h3>' + esc(r.dishName) + ' ×' + r.quantity + '</h3><div class="body">';
    (r.batches || []).forEach(function (b) {
      h += '<div class="line"><span style="width:6vw">Batch ' + b.batch + '</span><span class="grow">' +
        (b.failed ? '<span class="bad">✗ The pot boiled over – Burnt Leftovers</span>' : pips(b.stars) + ' &nbsp;' + b.portions + (r.produced.type === 'dish' ? ' portion' + (b.portions > 1 ? 's' : '') : '')) + '</span></div>';
    });
    h += '<div class="detail"><hr>';
    var by = r.produced && r.produced.byStar ? r.produced.byStar : [0, 0, 0, 0, 0], parts = [];
    for (var s = 5; s >= 1; s--) if (by[s - 1]) parts.push(STAR + s + ' ×' + by[s - 1]);
    if (parts.length) h += '<div class="big">+' + total(by) + ' ' + esc(r.produced.name) + ' (' + parts.join(', ') + ')</div>';
    if (r.aging && r.aging.length) r.aging.forEach(function (a) { h += '<div class="big">' + a.qty + ' ' + esc(itemName(a.id)) + ' ' + pips(a.stars) + (r.job ? ' cooking - ready in ' + mins(a.readyInMinutes) + ', pick up at the ' + esc(r.stationName || '') : ' now aging (' + mins(a.readyInMinutes) + ')') + '</div>'; });
    if (r.byproducts && r.byproducts.burnt_leftovers) h += '<div>+' + total(r.byproducts.burnt_leftovers) + ' Burnt Leftovers</div>';
    h += '<div>+' + r.xpGained + ' Cooking XP</div>';
    if (r.levelUp) {
      h += '<div class="levelup">LEVEL UP! Cooking Level ' + r.levelUp.to + '</div>';
      if (r.levelUp.newDishNames && r.levelUp.newDishNames.length) h += '<div>New recipes: ' + esc(r.levelUp.newDishNames.join(', ')) + '</div>';
    }
    if (r.gameMinutesPassed > 0) h += '<div class="dim">' + mins(r.gameMinutesPassed) + ' passed</div>';
    h += '</div></div>';
    h += '<div class="foot">' + (S.device === 'gamepad' ? '<span><b>A</b> cook again</span><span><b>B</b> back to cookbook</span>' : '<span><b>Enter</b> cook again</span><span><b>Ins</b> back to cookbook</span>') +
      '<span class="hbtn" data-act="again">Cook again</span><span class="hbtn" data-act="tobook">Cookbook</span></div></div>';
    return h;
  }

  function helpHtml() {
    var g = S.device === 'gamepad', rows;
    if (g) rows = [['D-pad ↑↓ / Left stick', 'move'], ['Left stick ◀▶', 'switch column, change star or value'], ['Right stick ◀▶', 'category tabs'],
      ['Right stick ↑↓', 'scroll'], ['A', 'select / confirm / cook'], ['B', 'back (closes on the top level)'], ['X', 'auto-fill best stars (twice: cheapest)'],
      ['X / F', 'quick filter: starters, mains, meat, boar, fish ...'], ['Left stick click', 'show all recipes / only what you can cook now / only what is missing something'], ['Cooking Level list', '"All levels" shows every recipe at once'], ['Right stick click', 'sort: level / name / stock'], ['View / Back', 'this help']];
    else rows = [['Arrows / W A S D', 'move; left/right changes star or value'], ['Enter / Space', 'select / confirm'], ['Insert', 'back'], ['Esc', 'close the menu'],
      ['Q / E', 'category tabs'], ['1 - 5', 'star of the selected slot'], ['F', 'auto-fill best stars (twice: cheapest)'], ['+ / -  (mouse wheel)', 'quantity'], ['C', 'cook'], ['H', 'this help'],
      ['Mouse', 'click selects, right click goes back, wheel scrolls']];
    var h = '<div class="box"><h3>Controls</h3><div class="body"><div class="helpgrid">';
    rows.forEach(function (r) { h += '<b>' + esc(r[0]) + '</b><span>' + esc(r[1]) + '</span>'; });
    h += '</div><div class="facts">Quality: the stars of your ingredients (main ingredients count double, seasoning half), your Cooking Level above the recipe level, cookware and filled optional slots raise it; difficulty lowers it. ' +
      'The result is at most one star above your best ingredient.</div></div><div class="foot"><span class="hbtn" data-act="closehelp">Close</span></div></div>';
    return h;
  }

  // ------------------------------------------------------------------------------------------ mouse bindings
  function on(sel, ev, fn) { var n = document.querySelectorAll(sel); for (var i = 0; i < n.length; i++) n[i].addEventListener(ev, fn); }

  function bindBook() {
    on('[data-tier]', 'click', function () { S.book.tierIdx = +this.getAttribute('data-tier'); S.book.col = 1; S.book.dishIdx = 0; savePrefs(); sound('select'); render(); });
    on('[data-tab]', 'click', function () { setTab(this.getAttribute('data-tab')); });
    on('[data-ticket]', 'click', function () { pinTicket(+this.getAttribute('data-ticket')); });
    on('[data-chip]', 'click', function () { S.prefs.chip = this.getAttribute('data-chip'); S.book.dishIdx = 0; S.book.col = 1; savePrefs(); sound('select'); render(); });
    on('[data-dish]', 'click', function () { var i = +this.getAttribute('data-dish'); if (S.book.dishIdx === i && S.book.col === 1) openRecipe(); else { S.book.dishIdx = i; S.book.col = 1; render(); } });
    on('[data-dish]', 'dblclick', function () { S.book.dishIdx = +this.getAttribute('data-dish'); openRecipe(); });
    on('[data-aging]', 'click', function () { S.book.agingIdx = +this.getAttribute('data-aging'); collectAging(); });
    on('[data-act=filter]', 'click', function () { act('filter'); });
    on('[data-act=sort]', 'click', function () { act('sort'); });
  }

  function bindRecipe() {
    on('[data-slot]', 'click', function (e) {
      var k = +this.getAttribute('data-slot'), st = this.getAttribute('data-star');
      e.stopPropagation();
      S.recipe.focus = k;
      if (st) { setStar(k, +st); return; }
      openPicker(k);
    });
    on('[data-row]', 'click', function () {
      var r = this.getAttribute('data-row'), rows = recipeRows();
      S.recipe.focus = rows.indexOf(r);
      if (r === 'cook') cook(); else if (r === 'dist') toggleDist(); else render();
    });
    on('[data-act=qminus]', 'click', function (e) { e.stopPropagation(); setQty(S.recipe.quantity - 1); });
    on('[data-act=qplus]', 'click', function (e) { e.stopPropagation(); setQty(S.recipe.quantity + 1); });
    on('[data-act=fillbest]', 'click', function () { S.autofill = { t: 0, mode: '' }; autofill('best'); });
    on('[data-act=fillcheap]', 'click', function () { autofill('cheap'); });
    on('[data-row=qty]', 'wheel', function (e) { e.preventDefault(); setQty(S.recipe.quantity + (e.deltaY < 0 ? 1 : -1)); });
  }

  function bindOverlay() {
    on('[data-pcol]', 'click', function (e) { e.stopPropagation(); S.picker.row = +this.getAttribute('data-prow'); S.picker.col = +this.getAttribute('data-pcol'); pickerAccept(); });
    on('[data-prow]', 'click', function () { S.picker.row = +this.getAttribute('data-prow'); pickerAccept(); });
    on('[data-adec]', 'click', function (e) { e.stopPropagation(); pickerAdjust(+this.getAttribute('data-adec'), -1); });
    on('[data-ainc]', 'click', function (e) { e.stopPropagation(); pickerAdjust(+this.getAttribute('data-ainc'), 1); });
    on('[data-act=pconfirm]', 'click', function () { pickerConfirm(); });
    on('[data-act=pcancel]', 'click', function () { pickerCancel(); });
    on('[data-act=again]', 'click', function () { act('accept'); });
    on('[data-act=tobook]', 'click', function () { act('back'); });
    on('[data-act=closehelp]', 'click', function () { S.overlay = null; render(); });
  }

  // ------------------------------------------------------------------------------------------ actions
  function setTab(id) {
    if (S.book.tab === id) return;
    S.book.tab = id; S.book.dishIdx = 0; S.book.agingIdx = 0;
    if (id !== 'aging') S.prefs.lastCategory = id;
    savePrefs(); sound('tab'); render();
  }

  function cycleTab(d) {
    var tb = tabs(), i = 0;
    for (var k = 0; k < tb.length; k++) if (tb[k].id === S.book.tab) i = k;
    setTab(tb[(i + d + tb.length) % tb.length].id);
  }

  function savePrefs() {
    S.prefs.lastTier = currentTier();
    call('dis_savePrefs', { v: 1, prefs: S.prefs });
  }

  function openRecipe() {
    var list = bookDishes(), d = list[S.book.dishIdx];
    if (!d) return;
    S.recipe = newRecipe(d);
    S.recipe.quantity = 1;
    S.screen = 'recipe';
    S.prefs.lastDish = d.id;
    savePrefs();
    reallocAll();
    requestPreview();
    sound('select');
    render();
  }

  function setStar(k, st) {
    var s = S.recipe.slots[k];
    if (!s || !s.item) return;
    s.primary = clamp(st, 1, 5); s.manual = false;
    sound('select');
    changed();
  }

  function stepStar(k, d) {
    var s = S.recipe.slots[k];
    if (!s || !s.item) return;
    var row = stockRow(s.item), st = s.primary;
    for (var i = 0; i < 5; i++) { st += d; if (st < 1 || st > 5) return; if (row[st - 1] > 0) break; }
    setStar(k, st);
  }

  function setQty(q) {
    var r = S.recipe, max = Math.max(1, Math.min(S.limits.batchMax || 5, maxQuantity() || 1));
    q = clamp(q, 1, max);
    if (q === r.quantity) { sound('error'); return; }
    r.quantity = q;
    sound('select');
    changed();
  }

  function toggleDist() {
    var r = S.recipe;
    r.distribution = r.distribution === 'best' ? 'even' : 'best';
    S.prefs.distribution = r.distribution;
    savePrefs();
    changed();
  }

  function cook() {
    var r = S.recipe, p = r && r.preview;
    if (!r || S.cooking) return;
    if (!p || !p.valid || p.requestId !== r.pending) {
      sound('error');
      toast(p && p.errors && p.errors.length ? p.errors[0] : 'Choose all ingredients first.');
      return;
    }
    var req = buildRequest();
    S.cooking = { requestId: req.requestId, started: Date.now() };
    $('fade').className = 'on';
    sound('cook');
    setTimeout(function () { call('dis_cook', req); }, 450);
  }

  function finishCook(fn) {
    var wait = S.cooking ? Math.max(0, FADE_MIN_MS - (Date.now() - S.cooking.started)) : 0;
    setTimeout(function () { S.cooking = null; fn(); $('fade').className = ''; render(); }, wait);
  }

  function openPicker(k) {
    var s = S.recipe.slots[k];
    S.picker = { slot: k, row: 0, col: s.primary || 3, backup: { item: s.item, primary: s.primary, alloc: JSON.parse(JSON.stringify(s.alloc)), manual: s.manual } };
    var rows = pickerRows();
    for (var i = 0; i < rows.length; i++) if ((rows[i].kind === 'item' && rows[i].id === s.item) || (rows[i].kind === 'none' && !s.item)) S.picker.row = i;
    S.overlay = 'picker';
    sound('select');
    render();
  }

  function pickerAccept() {
    var pk = S.picker, s = S.recipe.slots[pk.slot], rows = pickerRows(), r = rows[pk.row];
    if (!r) return;
    if (r.kind === 'none') {
      if (!s.item) { pickerConfirm(); return; }
      s.item = null; s.alloc = {}; s.manual = false; sound('select'); changed(); return;
    }
    if (r.kind === 'alloc') { pickerConfirm(); return; }
    if (s.item === r.id && s.primary === pk.col) { pickerConfirm(); return; }
    s.item = r.id; s.primary = pk.col; s.manual = false;
    sound('select');
    changed();
  }

  function pickerAdjust(star, d) {
    var pk = S.picker, s = S.recipe.slots[pk.slot];
    if (!s.item) return;
    var cur = s.alloc[star] || 0, max = avail(pk.slot, s.item, star), nv = clamp(cur + d, 0, max);
    if (nv === cur) { sound('error'); return; }
    if (nv) s.alloc[star] = nv; else delete s.alloc[star];
    s.manual = true;
    sound('select');
    requestPreview();
    render();
  }

  function pickerConfirm() {
    var s = S.recipe.slots[S.picker.slot];
    if (s.item && allocSum(s) !== need(s)) { sound('error'); toast('The allocation must add up to ' + need(s) + '.'); return; }
    S.overlay = null; S.picker = null;
    sound('select');
    changed();
  }

  function pickerCancel() {
    var pk = S.picker, s = S.recipe.slots[pk.slot], b = pk.backup;
    s.item = b.item; s.primary = b.primary; s.alloc = b.alloc; s.manual = b.manual;
    S.overlay = null; S.picker = null;
    sound('back');
    changed();
  }

  function pickerAutofill(mode) {
    var pk = S.picker, s = S.recipe.slots[pk.slot], n = need(s), best = null, bestScore = null, bestAlloc = null;
    s.def.options.forEach(function (id) {
      var left = n, a = {}, sum = 0, order = mode === 'best' ? [5, 4, 3, 2, 1] : [1, 2, 3, 4, 5];
      order.forEach(function (st) { var t = Math.min(left, avail(pk.slot, id, st)); if (t > 0) { a[st] = t; left -= t; sum += t * st; } });
      if (left > 0) return;
      var score = mode === 'best' ? sum : -sum;
      if (bestScore === null || score > bestScore) { best = id; bestScore = score; bestAlloc = a; }
    });
    if (!best) { sound('error'); toast('Not enough of any fitting ingredient.'); return; }
    s.item = best; s.alloc = bestAlloc; s.manual = true;
    var top = mode === 'best' ? 0 : 6;
    for (var st in bestAlloc) top = mode === 'best' ? Math.max(top, +st) : Math.min(top, +st);
    s.primary = top;
    var rows = pickerRows();
    for (var i = 0; i < rows.length; i++) if (rows[i].kind === 'item' && rows[i].id === best) pk.row = i;
    pk.col = top;
    requestPreview();
    render();
  }

  function collectAging() {
    var a = S.aging[S.book.agingIdx];
    if (!a) return;
    if (a.readyInMinutes > 0) { sound('error'); toast(a.name + ' needs ' + mins(a.readyInMinutes) + ' more.'); return; }
    call('dis_collectAging', { v: 1, index: a.index });
  }

  function close() {
    if (S.cooking) return;
    S.overlay = null;
    call('dis_close', {});
  }

  // one abstract action from the DLL (controller/keyboard) or the mouse
  function act(a) {
    if (!S.open || S.cooking) return;
    if (a === 'close') { close(); return; }
    if (a === 'help') { S.overlay = S.overlay === 'help' ? null : (S.overlay ? S.overlay : 'help'); render(); return; }
    if (a === 'scrollUp' || a === 'scrollDown') {
      var el = document.querySelector('.box .body') || $('detail') || $('slotList');
      if (el) el.scrollTop += a === "scrollUp" ? -150 : 150;
      return;
    }
    if (S.overlay === 'help') { if (a === 'back' || a === 'accept') { S.overlay = null; render(); } return; }
    if (S.overlay === 'result') {
      if (a === 'accept' || a === 'cook') { S.overlay = null; S.result = null; changed(); }
      else if (a === 'back') { S.overlay = null; S.result = null; S.screen = 'book'; S.recipe = null; sound('back'); render(); }
      return;
    }
    if (S.overlay === 'picker') { pickerAct(a); return; }
    if (S.screen === 'book') bookAct(a); else recipeAct(a);
  }

  function bookAct(a) {
    var b = S.book;
    if (a === 'tabPrev') { cycleTab(-1); return; }
    if (a === 'tabNext') { cycleTab(1); return; }
    if (a === 'filter') {
      var si = 0; for (var q = 0; q < SHOWS.length; q++) if (SHOWS[q].id === S.prefs.show) si = q;
      S.prefs.show = SHOWS[(si + 1) % SHOWS.length].id; S.prefs.onlyCookable = S.prefs.show === 'cookable';
      S.book.dishIdx = 0; savePrefs(); sound('select'); render(); return;
    }
    if (a === 'autofill' || a === 'chipNext') { cycleChip(1); return; }
    if (a === 'chipPrev') { cycleChip(-1); return; }
    if (a === 'sort') { S.prefs.sort = { level: 'name', name: 'stock', stock: 'level' }[S.prefs.sort] || 'level'; savePrefs(); sound('select'); render(); return; }
    if (b.col === 0) {
      if (a === 'up' || a === 'down') stepTier(a === 'up' ? -1 : 1);
      else if (a === 'right' || a === 'accept') { b.col = 1; sound('select'); render(); }
      else if (a === 'back') close();
      return;
    }
    if (b.tab === 'cookplan') {
      if (a === 'accept') call('dis_cookplan', {});
      else if (a === 'left' || a === 'back') { b.col = 0; sound('back'); render(); }
      return;
    }
    if (b.tab === 'aging') {
      if (a === 'up' || a === 'down') { b.agingIdx = clamp(b.agingIdx + (a === 'up' ? -1 : 1), 0, Math.max(0, S.aging.length - 1)); render(); }
      else if (a === 'accept') collectAging();
      else if (a === 'left' || a === 'back') { b.col = 0; sound('back'); render(); }
      return;
    }
    var n = bookDishes().length;
    // empty recipe list (e.g. a locked level): up/down changes the Cooking Level instead of doing nothing (user test point 11)
    if ((a === 'up' || a === 'down') && !n) { stepTier(a === 'up' ? -1 : 1); return; }
    if (a === 'up' || a === 'down') { b.dishIdx = (b.dishIdx + (a === 'up' ? -1 : 1) + n) % n; sound('select'); render(); }
    else if (a === 'accept' || a === 'right') { if (a === 'accept') openRecipe(); }
    else if (a === 'left' || a === 'back') { b.col = 0; sound('back'); render(); }
  }

  function stepTier(d) {
    var b = S.book, ni = clamp(b.tierIdx + d, 0, S.tiers.length - 1);
    if (ni === b.tierIdx) { sound('error'); return; }
    b.tierIdx = ni; b.dishIdx = 0; savePrefs(); sound('select'); render();
  }

  function recipeAct(a) {
    var r = S.recipe, rows = recipeRows(), row = rows[r.focus];
    var k = row.indexOf('slot') === 0 ? +row.slice(4) : -1;
    if (a === 'up' || a === 'down') { r.focus = (r.focus + (a === 'up' ? -1 : 1) + rows.length) % rows.length; render(); return; }
    if (a === 'back') { S.screen = 'book'; S.recipe = null; sound('back'); render(); return; }
    if (a === 'cook') { cook(); return; }
    if (a === 'autofill') { autofill(autofillPress()); return; }
    if (a === 'plus') { setQty(r.quantity + 1); return; }
    if (a === 'minus') { setQty(r.quantity - 1); return; }
    if (a.indexOf('star') === 0 && k >= 0) { setStar(k, +a.slice(4)); return; }
    if (a === 'left' || a === 'right') {
      var d = a === 'left' ? -1 : 1;
      if (k >= 0) stepStar(k, d);
      else if (row === 'qty') setQty(r.quantity + d);
      else if (row === 'dist') toggleDist();
      return;
    }
    if (a === 'accept') {
      if (k >= 0) openPicker(k);
      else if (row === 'dist') toggleDist();
      else if (row === 'cook') cook();
      else if (row === 'qty') { r.focus = rows.indexOf('cook'); render(); }
    }
  }

  function pickerAct(a) {
    var pk = S.picker, rows = pickerRows(), r = rows[pk.row];
    if (a === 'up' || a === 'down') { pk.row = clamp(pk.row + (a === 'up' ? -1 : 1), 0, rows.length - 1); render(); return; }
    if (a === 'left' || a === 'right' || a === 'plus' || a === 'minus') {
      var d = (a === 'left' || a === 'minus') ? -1 : 1;
      if (r && r.kind === 'alloc') pickerAdjust(r.star, d);
      else { pk.col = clamp(pk.col + d, 1, 5); render(); }
      return;
    }
    if (a.indexOf('star') === 0) { pk.col = +a.slice(4); if (r && r.kind === 'item') pickerAccept(); else render(); return; }
    if (a === 'accept') { pickerAccept(); return; }
    if (a === 'back') { pickerCancel(); return; }
    if (a === 'autofill') { pickerAutofill(autofillPress()); return; }
    if (a === 'cook') { pickerConfirm(); }
  }

  // ------------------------------------------------------------------------------------------ input with repeat
  var held = {};
  var REPEATABLE = { up: 1, down: 1, left: 1, right: 1, plus: 1, minus: 1, scrollUp: 1, scrollDown: 1 };

  // controller in use: hide the mouse pointer (the right stick moved it, user test 09.12.2026 point 13)
  function setDevice(d) { S.device = d || 'kbm'; document.body.className = S.device === 'gamepad' ? 'gp' : ''; }

  function input(action, pressed, device) {
    if (device && device !== S.device) { setDevice(device); render(); }
    if (!pressed) { if (held[action]) { clearTimeout(held[action]); delete held[action]; } return; }
    act(action);
    if (REPEATABLE[action]) {
      if (held[action]) clearTimeout(held[action]);
      var tick = function () { act(action); held[action] = setTimeout(tick, REPEAT_RATE); };
      held[action] = setTimeout(tick, REPEAT_DELAY);
    }
  }

  function releaseAll() { for (var k in held) clearTimeout(held[k]); held = {}; }

  // ------------------------------------------------------------------------------------------ messages from the DLL
  function applyDishStates(list) {
    (list || []).forEach(function (u) { var d = S.dishById[u.id]; if (d) { d.locked = u.locked; d.lockReason = u.lockReason; d.maxCookable = u.maxCookable; } });
  }

  function receive(type, data) {
    // 10.12.: the page starts invisible (class 'boot') so nothing flashes while Prisma creates the view at game start
    if (/\.init$/.test(type)) document.body.classList.remove('boot');
    try {
      if (type === 'dis.init') return onInit(data);
      if (type === 'dis.close') { S.open = false; releaseAll(); $('wrap').className = ''; S.overlay = null; S.cooking = null; $('fade').className = ''; return; }
      if (!S.open) return;
      if (type === 'dis.preview.result') {
        if (S.recipe && data.requestId === S.recipe.pending) { S.recipe.preview = data; render(); }
        return;
      }
      if (type === 'dis.stock') {
        if (data.stock) S.stock = data.stock;
        if (data.dishStock) S.dishStock = data.dishStock;
        if (data.spoil) S.spoil = data.spoil;
        if (data.dishSpoil) S.dishSpoil = data.dishSpoil;
        if (data.limits) S.limits = data.limits;
        if (data.player) S.player = data.player;
        if (data.aging) S.aging = data.aging;
        if (data.stationUse) S.stationUse = data.stationUse;
        if (data.tickets) S.tickets = data.tickets;
        if (data.tiers) S.tiers = [{ tier: 0, name: 'All levels', minLevel: 0, unlocked: true }].concat(data.tiers);
        applyDishStates(data.dishes);
        if (data.messages && data.messages.length) toast(data.messages.join(' '), true);
        if (S.recipe && !S.cooking && S.overlay !== 'result') { reallocAll(); requestPreview(); }
        render();
        return;
      }
      if (type === 'dis.cook.result') {
        finishCook(function () {
          S.result = data;
          if (data.player) S.player = data.player;
          S.overlay = 'result';
          if (S.recipe) { S.recipe.preview = null; }
        });
        return;
      }
      if (type === 'dis.error') {
        finishCook(function () { toast(data.message || 'Cooking failed.'); if (S.recipe) { reallocAll(); requestPreview(); } });
        return;
      }
    } catch (e) {
      log('receive ' + type + ' failed: ' + e + ' ' + (e.stack || ''));
    }
  }

  function onInit(d) {
    S.open = true;
    setDevice((d.input && d.input.device) || 'kbm');
    S.station = d.station || '';
    S.stationUse = d.stationUse || null;
    S.tickets = d.tickets || []; S.pin = -1;
    S.service = !!d.service;
    S.stationName = d.stationName || 'Kitchen';
    S.items = d.items || {}; S.groups = d.groups || {}; S.stock = d.stock || {}; S.dishStock = d.dishStock || {}; S.spoil = d.spoil || {}; S.dishSpoil = d.dishSpoil || {};
    S.dishes = d.dishes || []; S.dishById = {};
    S.dishes.forEach(function (x) { S.dishById[x.id] = x; });
    S.tiers = [{ tier: 0, name: 'All levels', minLevel: 0, unlocked: true }].concat(d.tiers || []); S.categories = (d.categories || []).filter(function (c) { return true; }); S.stations = d.stations || [];
    S.player = d.player || {}; S.limits = d.limits || {}; S.kitchen = d.kitchen || {}; S.aging = d.aging || [];
    var p = d.prefs || {};
    S.prefs = { lastTier: p.lastTier === 0 ? 0 : (p.lastTier || 1), lastCategory: p.lastCategory || 'all', sort: p.sort || 'level', onlyCookable: !!p.onlyCookable,
      show: p.show || (p.onlyCookable ? 'cookable' : 'all'), chip: p.chip || 'all', distribution: p.distribution || 'even', lastDish: p.lastDish || '' };
    S.screen = 'book'; S.overlay = null; S.recipe = null; S.picker = null; S.result = null; S.cooking = null;
    S.book = { col: 1, tierIdx: 0, dishIdx: 0, tab: 'all', agingIdx: 0 };
    // restore the last tier / category; never open on a locked tier
    for (var i = 0; i < S.tiers.length; i++) if (S.tiers[i].tier === S.prefs.lastTier) S.book.tierIdx = i;
    if (S.tiers[S.book.tierIdx] && !S.tiers[S.book.tierIdx].unlocked) S.book.tierIdx = 0;
    var tb = tabs();
    for (var k = 0; k < tb.length; k++) if (tb[k].id === S.prefs.lastCategory && tb[k].id !== 'aging' && tb[k].id !== 'cookplan') S.book.tab = tb[k].id;
    var list = bookDishes();
    for (var j = 0; j < list.length; j++) if (list[j].id === S.prefs.lastDish) S.book.dishIdx = j;
    $('fade').className = '';
    $('wrap').className = 'open';
    render();
  }

  // ------------------------------------------------------------------------------------------ boot
  $('btnClose').addEventListener('click', function () { close(); });
  $('btnHelp').addEventListener('click', function () { act('help'); });
  document.addEventListener('contextmenu', function (e) { e.preventDefault(); if (S.open) act('back'); });
  window.addEventListener('blur', releaseAll);
  window.onerror = function (msg, src, line) { log('JS error: ' + msg + ' (line ' + line + ')'); };

  window.DIS = { receive: receive, input: input, _state: S };
  call('dis_ready', {});
})();
