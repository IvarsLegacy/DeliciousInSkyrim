/* Delicious in Skyrim - Prisma garden menu (04_Garten.md + user decisions of 08./09.12.2026).
 * The DLL is the only truth for plots, stocks and rolls; this page shows the beds and sends actions.
 * C++ -> JS: DIS.receive(type, payload) with garden.init / garden.state / garden.result / garden.close,
 *            DIS.input(action, pressed, device)
 * JS -> C++: dis_garden_ready, dis_garden_action {op,...}, dis_garden_sound, dis_garden_close, dis_garden_log
 * One panel per station (user decision 09.12.2026, point 31): init.focus.panel =
 *   plot     - one bed (or its build site): plant / care / fertilise / harvest / bed & border, nothing else
 *   site     - build site of one station upgrade (seed table, compost heap, stables ...)
 *   seeds | compost | animals | pond - only that station
 *   overview - architect's table (and the generic "plots" mode): garden upgrades + all beds; the only panel with tabs
 * Controller (user layout, no Y / D-pad left-right / shoulders / triggers): D-pad up/down + left stick move,
 *   left stick left/right open/close a group, change star or amount, A select, B back, View help;
 *   overview only: right stick left/right tabs, X harvest all ripe, left stick click water all.
 *   Keyboard: arrows/WASD, Enter, Insert back, Esc close, Q/E tabs, 1-5 star, +/- amount, F/R (overview), H help.
 * Garden block 2 (10.12.2026): a bed has 6 slots x 2 plants, crop per slot (big crops take 2 slots, special fruit trees 4).
 *   Bed panel: one row per slot (A = slot menu: plant here / harvest / clear), 'Plant all free slots with...', care for the whole bed.
 * Plain ES5 (Ultralight). All visible texts are English. */
(function () {
  'use strict';

  var STAR = '★';
  var REPEAT_DELAY = 260, REPEAT_RATE = 55, FADE_MIN_MS = 900;
  var PLOT_AREAS = { bed: 1, field: 1, orchard: 1, greenhouse: 1 };
  var BEDLIKE = { bed: 1, field: 1 };   // 10.12.: field plots are full beds too (slots, any crop incl. grain)
  var BUILD_TABS = [{ id: 'b_beds', name: 'Beds' }, { id: 'b_garden', name: 'Garden' }, { id: 'b_yard', name: 'Work Yard' }, { id: 'b_store', name: 'Storage' }, { id: 'b_animals', name: 'Stables' }];
  var OVERVIEW_TABS = BUILD_TABS.concat([{ id: 'bed', name: 'My Beds' }, { id: 'field', name: 'My South Beds' }, { id: 'orchard', name: 'Orchard' }, { id: 'greenhouse', name: 'Greenhouse' }]);
  var BENCH_TABS = [{ id: 'tools', name: 'Tools' }, { id: 'bows', name: 'Bows' }, { id: 'custom', name: 'Custom Tool' }, { id: 'refine', name: 'Refinement' }];   // 12.12.: pages of the tool bench
  var PANEL_TITLE = { seeds: 'Seed Table', compost: 'Compost Heap', animals: 'Animals', pond: 'Fish Pond', terrace: 'Stone Terrace', overview: "Architect's Table", site: 'Build Site', station: 'Station' };
  var STAGE_NAME = { empty: 'Empty', seeded: 'Seeded', sprout: 'Sprouting', young: 'Young plants', grown: 'Growing', ripe: 'Ripe', withered: 'Withered' };
  var CAT_NAME = { vegetable: 'Vegetables', herb: 'Herbs', fruit: 'Fruit', exotic: 'Exotic plants', grain: 'Grain', legume: 'Legumes', spice: 'Spices', oilseed: 'Oil seeds', brewing: 'Brewing plants' };

  var S = {
    open: false, device: 'kbm', st: null, panel: 'overview', fromOverview: false, site: '', tab: 'bed', col: 0, plotIdx: 0, bedRow: 0,
    grp: { build: true, plant: true, care: true, bed: false, slots: true }, overlay: null, plant: null, result: null,
    seeds: { row: 0, star: 1, batches: 1, focus: 0 }, compost: { row: 0, batches: 1 }, build: { row: 0 }, animals: { row: 0, col: 0, act: 0 }, pond: { row: 0 }, terrace: { row: 0, sure: '' }, proc: { row: 0, qty: 1 }, bench: 'tools', cust: { kind: 0, ore: 7, wood: 0 }, confirm: null, busy: null, reqId: 0
  };

  // ------------------------------------------------------------------------------------------ helpers
  function $(id) { return document.getElementById(id); }
  function esc(s) { return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) { return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]; }); }
  function call(name, obj) { var f = window[name]; if (typeof f === 'function') { try { f(JSON.stringify(obj || {})); } catch (e) { /* ignore */ } } }
  function sound(id) { call('dis_garden_sound', { id: id }); }
  function log(m) { call('dis_garden_log', { msg: String(m) }); }
  function clamp(v, a, b) { return v < a ? a : (v > b ? b : v); }
  function total(a) { var t = 0; for (var i = 0; i < (a ? a.length : 0); i++) t += a[i] || 0; return t; }
  function pips(n) { if (n >= 6) return '<span class="legend">Legendary</span>'; var s = ''; for (var i = 1; i <= 5; i++) s += i <= n ? STAR : '<span class="e">' + STAR + '</span>'; return '<span class="pips">' + s + '</span>'; }
  // block 5 (11.12.2026, user): Legendary seeds (forest only) = 6th column of the plant list, gold; planted they give only 5-star produce
  function seedsOf(c, star) { return star >= 6 ? (c.legendary || 0) : (c.seeds[star - 1] || 0); }
  function starLbl(star) { return star >= 6 ? '<span class="legend">Legendary</span>' : STAR + star; }
  function starTxt(star) { return star >= 6 ? '(Legendary)' : STAR + star; }
  function hours(h) { h = Math.max(0, Math.round(h)); if (h < 1) return '< 1 h'; if (h < 48) return h + ' h'; return Math.floor(h / 24) + ' d ' + (h % 24 ? (h % 24) + ' h' : ''); }
  // 11.12. (user): remaining game time, short ("5 h", "1 day 3 h", "45 min"); game hours, so sleeping / waiting count
  function left(h) {
    if (h == null || h < 0) return '';
    var m = Math.round(h * 60); if (m < 60) return m <= 1 ? 'a moment' : m + ' min';
    var t = Math.round(h); if (t < 24) return t + ' h';
    var d = Math.floor(t / 24), r = t % 24; return d + (d === 1 ? ' day' : ' days') + (r ? ' ' + r + ' h' : '');
  }
  // timing lines of one planting (slot or old single-crop plot), computed by the DLL at the current conditions
  function timingRows(s) {
    var T = s.timing, h = '';
    if (!T || s.withered) return h;
    if (s.dormant) return '<div class="kv"><span>Growth</span><span class="lock">resting - out of season</span></div>';
    if (!s.ripe) {
      if (T.nextStage && T.nextStage !== 'ripe' && T.nextStageH >= 0) h += '<div class="kv"><span>Next stage</span><span>' + esc(STAGE_NAME[T.nextStage] || T.nextStage) + ' in ' + left(T.nextStageH) + '</span></div>';
      if (T.ripeH >= 0) h += '<div class="kv"><span>' + ((s.harvestsDone || 0) > 0 ? 'Next harvest' : 'Ripe') + ' in</span><span>' + left(T.ripeH) + '</span></div>';
      if (T.dryNow) h += '<div class="kv"><span>Soil</span><span class="bad">dry - growing slower (' + Math.round((T.dryRate || 0.6) * 100) + ' %) · water for a bonus</span></div>';
      if (T.slowedBy < 0.999) h += '<div class="kv"><span>Pests / weeds</span><span class="bad">slower (' + Math.round(T.slowedBy * 100) + ' %)</span></div>';
    }
    return h;
  }
  function timingShort(s) {
    var T = s.timing; if (!T || s.withered || s.ripe) return '';
    if (s.dormant) return 'resting';
    return T.ripeH >= 0 ? (((s.harvestsDone || 0) > 0) ? 'harvest in ' : 'ripe in ') + left(T.ripeH) + (T.dryNow ? ' · dry' : '') : '';
  }
  function pct(x) { return Math.round((x || 0) * 100) + '%'; }
  function toast(msg, info) { var t = $('toast'); t.textContent = msg; t.className = 'show' + (info ? ' info' : ''); clearTimeout(toast.t); toast.t = setTimeout(function () { t.className = ''; }, 4200); }
  function area(id) { var a = S.st && S.st.areas || []; for (var i = 0; i < a.length; i++) if (a[i].id === id) return a[i]; return { id: id, unlocked: 0, total: 0, capacity: 1, muOffset: -0.4 }; }
  function crop(id) { var c = S.st && S.st.crops || []; for (var i = 0; i < c.length; i++) if (c[i].id === id) return c[i]; return null; }
  function catName(c) { return CAT_NAME[c] || (c ? c.charAt(0).toUpperCase() + c.slice(1) : 'Other'); }
  function isPlotTab() { return !!PLOT_AREAS[S.tab]; }
  function plotsOf(a) { return (S.st && S.st.plots || []).filter(function (p) { return p.area === a; }); }
  function curPlot() { return plotsOf(S.tab)[S.plotIdx]; }
  function plotTitle(p) { if (!p || p.area === 'bed' || p.area === 'field') return 'Garden Bed'; return (p.area === 'orchard' ? 'Orchard plot ' : 'Greenhouse bed ') + (p.index + 1); }   // 11.12. user: no number - the menu always belongs to that bed
  // the gamepad never needs the mouse pointer: hide it (right stick moved it around, user test point 13)
  function setDevice(d) { S.device = d || 'kbm'; document.body.className = S.device === 'gamepad' ? 'gp' : ''; }
  function normalDist(mu, sigma) {
    var p = [0, 0, 0, 0, 0], sum = 0; sigma = Math.max(0.05, sigma || 0.75);
    for (var s = 1; s <= 5; s++) { var d = s - mu; p[s - 1] = Math.exp(-(d * d) / (2 * sigma * sigma)); sum += p[s - 1]; }
    for (var k = 0; k < 5; k++) p[k] /= sum || 1;
    return p;
  }
  function distHtml(mu) {
    var d = normalDist(mu, S.st.tuning.sigma), h = '';
    for (var i = 0; i < 5; i++) { var pc = Math.round(d[i] * 100); h += '<div class="distrow"><span class="lab">' + STAR + (i + 1) + '</span><div class="bar"><div class="fill" style="width:' + pc + '%"></div></div><span class="pc">' + pc + '%</span></div>'; }
    return h;
  }
  function costShort(c) {
    if (!c) return '';
    var parts = (c.materials || []).map(function (m) { return m.qty + ' ' + m.name + (m.minStars > 1 ? ' ' + STAR + m.minStars + '+' : ''); });
    if (c.reputation) parts.push(Math.round(c.reputation) + ' reputation');   // economy block 11.12.: never a gold cost
    return parts.join(', ') || 'free';
  }
  function costHtml(c) {
    if (!c) return '';
    var h = '';
    (c.materials || []).forEach(function (m) { h += '<div class="kv"><span>' + esc(m.name) + (m.minStars > 1 ? ' ' + STAR + m.minStars + '+' : '') + '</span><span class="' + (m.have >= m.qty ? 'ok' : 'bad') + '">' + m.have + ' / ' + m.qty + '</span></div>'; });
    if (c.reputation) h += '<div class="kv"><span>Reputation</span><span class="' + ((S.st.reputation || 0) >= c.reputation ? 'ok' : 'bad') + '">' + (S.st.reputation || 0) + ' / ' + Math.round(c.reputation) + '</span></div>';
    return h || '<div class="sub">Free.</div>';
  }
  function borderName(id) { var all = S.st.bordersByArea || { bed: S.st.borders || [] }; for (var a in all) for (var i = 0; i < all[a].length; i++) if (all[a][i].id === id) return all[a][i].name; return id || ''; }
  function slotLabel(p, s) { var c = crop(s.crop), n = s.size || (c && c.slots) || 1, k = s.slot + 1; return n > 1 ? 'Patches ' + k + '-' + (n === 2 ? k + 1 : k + 3) : 'Patch ' + k; }
  function slotState(s) {
    if (!s.crop) return '<span class="dim">free</span>';
    if (s.withered) return '<span class="bad">withered</span>';
    if (s.ripe) return '<span class="ok">ripe</span>';
    return esc(STAGE_NAME[s.stage] || s.stage) + ' ' + pct(s.progress) + (s.dormant ? ' <span class="lock">resting</span>' : '');
  }
  function bedSlots(p) { return (p && p.slots || []).filter(function (s) { return s.partOf == null; }); }
  function cropSlotsText(c) { return c && c.slots > 1 ? c.slots + ' patches' : '1 patch'; }
  function fert(id) { var f = S.st.fertilisers || []; for (var i = 0; i < f.length; i++) if (f[i].id === id) return f[i]; return null; }

  // ------------------------------------------------------------------------------------------ bed panel model
  // groups of short actions; prices, requirements and explanations go to the info area (act.info / act.why)
  function bedGroups(p) {
    var g = [];
    if (!p || p.locked) return g;
    if (!p.built) {
      if (p.buildingHours != null) return g;
      var lvl = (S.st.player.level || 1) < p.siteLevel, miss = !!(p.cost && p.cost.missing);
      g.push({ id: 'build', name: 'Build', acts: [{ id: 'build', label: 'Build ' + (p.area === 'orchard' ? 'orchard plot' : 'bed'),
        dis: lvl || miss, why: lvl ? 'Needs Gardening level ' + p.siteLevel + '.' : 'Some materials are missing.',
        info: '<div class="sub">Construction takes a few hours; you get a message when it is finished.</div>' + (p.siteLevel > 1 ? '<div class="kv"><span>Gardening</span><span class="' + (lvl ? 'bad' : 'ok') + '">' + (S.st.player.level || 1) + ' / ' + p.siteLevel + '</span></div>' : '') + costHtml(p.cost) }] });
      return g;
    }
    if (p.slotted) return slotBedGroups(p);
    var can = S.st.can.water, care = [], bed = [];
    if (!p.crop) {
      var have = (S.st.crops || []).filter(function (c) { return (c.plot === p.area || (BEDLIKE[c.plot] && BEDLIKE[p.area])) && c.plantable !== false && total(c.seeds) > 0; }).length;
      g.push({ id: 'plant', name: 'Plant', acts: [{ id: 'plant', label: 'Choose seeds...', dis: !have, why: 'You have no seeds for this bed. Make seeds at the Seed Table or buy them.',
        info: '<div class="sub">' + have + ' kind' + (have === 1 ? '' : 's') + ' of seeds in your stores. Up to ' + area(p.area).capacity + ' plants fit here.</div>' }] });
    } else if (p.withered) {
      care.push({ id: 'clear', label: 'Clear bed', info: '<div class="sub">All plants are dead. Clear the bed, then plant again.</div>' });
    } else {
      if (p.ripe) care.push({ id: 'harvest', label: 'Harvest', info: '<div class="sub">' + p.plants + ' plant' + (p.plants > 1 ? 's are' : ' is') + ' ripe.</div>' });
      (p.problems || []).forEach(function (pr) {
        care.push({ id: 'cure', problem: pr.id, label: pr.action, dis: !pr.canCure, why: 'You need: ' + (pr.cure || 'the right supplies') + '.',
          info: '<div class="sub"><span class="bad">' + esc(pr.name) + '</span> for ' + hours(pr.hours) + ' · plants die in ' + hours(pr.witherIn) + '</div>' + (pr.cure ? '<div class="kv"><span>Needs</span><span>' + esc(pr.cure) + '</span></div>' : '') });
      });
      if (!p.ripe) {
        var wc = Math.round(p.waterCost * 10) / 10, cw = Math.round(can * 10) / 10;
        care.push({ id: 'water', label: 'Water', dis: !p.needsWater || can + 1e-6 < p.waterCost,
          why: !p.needsWater ? 'The soil is still moist.' : 'Not enough water in the can - fill it at the well, a rain barrel or the pond.',
          info: '<div class="kv"><span>Uses</span><span>' + wc + ' of ' + cw + ' in the can</span></div><div class="sub">Moist soil grows faster and gives more and better produce.</div>' });
        if (!p.fertiliser) (S.st.fertilisers || []).forEach(function (f) {
          care.push({ id: 'fertilise', fert: f.id, label: 'Fertilise: ' + f.name, dis: f.have < f.units, why: 'You have ' + f.have + ' ' + f.name + ' (needs ' + f.units + ').',
            info: '<div class="kv"><span>Uses</span><span class="' + (f.have >= f.units ? 'ok' : 'bad') + '">' + f.units + ' (have ' + f.have + ')</span></div><div class="kv"><span>Effect</span><span>+' + f.qualityBonus + ' quality, ×' + f.yieldMult + ' yield</span></div>' });
        });
      }
      bed.push({ id: 'clear', label: 'Clear bed', confirm: true, info: '<div class="sub">Removes the plants without any yield.</div>' });
    }
    if (care.length) g.push({ id: 'care', name: p.ripe ? 'Harvest & care' : 'Care', acts: care });
    if (p.soilNext) bed.push({ id: 'soil', label: 'Improve soil: ' + p.soilNext.name, dis: !!(p.soilNext.cost && p.soilNext.cost.missing), why: 'Some materials are missing.',
      info: '<div class="kv"><span>Effect</span><span>+' + p.soilNext.qualityBonus + ' quality in this bed</span></div>' + costHtml(p.soilNext.cost) });
    ((S.st.bordersByArea || {})[p.area] || []).forEach(function (b) {
      // runde 4: borders this bed already paid for are free to switch back to (per bed)
      var owned = (p.ownedBorders || []).indexOf(b.id) >= 0;
      if (b.id !== p.border) bed.push({ id: 'border', border: b.id, label: 'Border: ' + b.name + (owned ? ' (unlocked)' : ''), dis: !owned && !!(b.cost && b.cost.missing), why: 'Some materials are missing.', info: '<div class="kv"><span>Effect</span><span>' + esc(b.bonus || 'No bonus') + '</span></div><div class="sub">' + (owned ? 'Already unlocked for this bed - switching back is free.' : 'Rebuilds the stone frame of this bed. Once bought, this bed keeps it unlocked.') + '</div>' + (owned ? '' : costHtml(b.cost)) });
    });
    if (bed.length) g.push({ id: 'bed', name: 'Bed & border', acts: bed });
    return g;
  }
  // garden block 2: slots + bed-wide care
  function slotBedGroups(p) {
    var g = [], can = S.st.can.water, care = [], bed = [], slots = [], plant = [];
    var haveSeeds = (S.st.crops || []).filter(function (c) { return (c.plot === p.area || (BEDLIKE[c.plot] && BEDLIKE[p.area])) && c.plantable !== false && total(c.seeds) > 0; }).length;
    bedSlots(p).forEach(function (s) {
      var c = crop(s.crop);
      slots.push({ id: 'slot', slot: s.slot, label: slotLabel(p, s) + ': ' + (s.crop ? (s.cropName || s.crop) : 'free'),
        info: s.crop ? '<div class="sub">' + esc(s.cropName) + ' ' + pips(s.seedStar) + ' · ' + s.plants + ' plant' + (s.plants !== 1 ? 's' : '') + ' · ' + slotState(s) + '</div>' +
          (s.ripe ? '<div class="sub ok">Ripe - A opens the patch to harvest it.</div>' : timingRows(s)) + (c && c.maxHarvests !== 1 ? '<div class="kv"><span>Harvests</span><span>' + (s.harvestsDone || 0) + (c.maxHarvests === 0 ? ' · regrows' : ' of ' + c.maxHarvests) + '</span></div>' : '')
          : '<div class="sub">Free patch. A: choose seeds for this patch.</div>' });
    });
    if (p.freeSlots > 0) plant.push({ id: 'plantall', label: 'Plant all free patches with...', dis: !haveSeeds, why: 'You have no seeds for this bed. Make seeds at the Seed Table or buy them.',
      info: '<div class="sub">' + p.freeSlots + ' free patch' + (p.freeSlots === 1 ? '' : 'es') + ' · 2 plants per patch (big crops take 2 patches, small trees 4).</div>' });
    if (p.ripeSlots > 0) care.push({ id: 'harvest', label: 'Harvest ripe patches (' + p.ripeSlots + ')', info: '<div class="sub">Harvests every ripe patch of this bed. Crops that grow again stay in their patch.</div>' });
    (p.problems || []).forEach(function (pr) {
      care.push({ id: 'cure', problem: pr.id, label: pr.action, dis: !pr.canCure, why: 'You need: ' + (pr.cure || 'the right supplies') + '.',
        info: '<div class="sub"><span class="bad">' + esc(pr.name) + '</span> for ' + hours(pr.hours) + ' · plants die in ' + hours(pr.witherIn) + '</div>' + (pr.cure ? '<div class="kv"><span>Needs</span><span>' + esc(pr.cure) + '</span></div>' : '') });
    });
    if (p.growingSlots > 0) {
      var wc = Math.round(p.waterCost * 10) / 10, cw = Math.round(can * 10) / 10;
      care.push({ id: 'water', label: 'Water', dis: !p.needsWater || can + 1e-6 < p.waterCost,
        why: !p.needsWater ? 'The soil is still moist.' : 'Not enough water in the can - fill it at the well, a rain barrel or the pond.',
        info: '<div class="kv"><span>Uses</span><span>' + wc + ' of ' + cw + ' in the can</span></div><div class="sub">Waters the whole bed. Moist soil grows faster and gives more and better produce.</div>' });
      if (p.fertilisable > 0) (S.st.fertilisers || []).forEach(function (f) {
        care.push({ id: 'fertilise', fert: f.id, label: 'Fertilise: ' + f.name, dis: f.have < f.units, why: 'You have ' + f.have + ' ' + f.name + ' (needs ' + f.units + ').',
          info: '<div class="kv"><span>Uses</span><span class="' + (f.have >= f.units ? 'ok' : 'bad') + '">' + f.units + ' (have ' + f.have + ')</span></div><div class="kv"><span>Effect</span><span>+' + f.qualityBonus + ' quality, ×' + f.yieldMult + ' yield for ' + p.fertilisable + ' growing patch' + (p.fertilisable === 1 ? '' : 'es') + '</span></div>' });
      });
    }
    if (p.plantings > 0) bed.push({ id: 'clear', label: 'Clear whole bed', confirm: true, info: '<div class="sub">Removes all plants of every patch without any yield.</div>' });
    if (p.soilNext) bed.push({ id: 'soil', label: 'Improve soil: ' + p.soilNext.name, dis: !!(p.soilNext.cost && p.soilNext.cost.missing), why: 'Some materials are missing.',
      info: '<div class="kv"><span>Effect</span><span>+' + p.soilNext.qualityBonus + ' quality in this bed</span></div>' + costHtml(p.soilNext.cost) });
    ((S.st.bordersByArea || {})[p.area] || []).forEach(function (b) {
      // runde 4: borders this bed already paid for are free to switch back to (per bed)
      var owned = (p.ownedBorders || []).indexOf(b.id) >= 0;
      if (b.id !== p.border) bed.push({ id: 'border', border: b.id, label: 'Border: ' + b.name + (owned ? ' (unlocked)' : ''), dis: !owned && !!(b.cost && b.cost.missing), why: 'Some materials are missing.', info: '<div class="kv"><span>Effect</span><span>' + esc(b.bonus || 'No bonus') + '</span></div><div class="sub">' + (owned ? 'Already unlocked for this bed - switching back is free.' : 'Rebuilds the stone frame of this bed. Once bought, this bed keeps it unlocked.') + '</div>' + (owned ? '' : costHtml(b.cost)) });
    });
    if (care.length) g.push({ id: 'care', name: p.ripeSlots ? 'Harvest & care' : 'Care', acts: care });
    g.push({ id: 'slots', name: 'Patches', acts: plant.concat(slots) });
    if (bed.length) g.push({ id: 'bed', name: 'Bed & border', acts: bed });
    return g;
  }
  function bedRows(p) {
    var gs = bedGroups(p), rows = [], single = gs.length === 1;
    gs.forEach(function (g) {
      var open = single || !!S.grp[g.id];
      if (!single) rows.push({ hdr: true, g: g, open: open });
      if (open) g.acts.forEach(function (a) { rows.push({ act: a, g: g, ind: !single }); });
    });
    return rows;
  }

  // ------------------------------------------------------------------------------------------ rendering
  function render() {
    if (!S.open || !S.st) return;
    renderHeader(); renderTabs();
    if (S.panel === 'plot') renderBed();
    else if (S.panel === 'site') renderSite();
    else if (S.panel === 'seeds') renderSeeds();
    else if (S.panel === 'compost') renderCompost();
    else if (S.panel === 'animals') renderAnimals();
    else if (S.panel === 'pond') renderPond();
    else if (S.panel === 'terrace') renderTerrace();
    else if (S.panel === 'station') renderStation();
    else if (isBuildTab()) renderBuild();
    else renderPlots();
    renderOverlay(); renderFooter();
  }

  function renderHeader() {
    var p = S.st.player || {}, pc = p.xpToNext > 0 ? Math.round(100 * p.xp / p.xpToNext) : 100;
    $('title').textContent = S.panel === 'plot' ? plotTitle(curPlot()) : S.panel === 'terrace' ? 'Stone Terrace' : S.panel === 'station' && S.st.station ? (S.st.station.name || 'Station') + (S.st.station.level ? ' ' + ['', 'I', 'II', 'III', 'IV', 'V'][S.st.station.level] : '') : (S.panel === 'animals' ? (S.housing === 'drover' ? "Brannoc's Livestock Cart" : ((stableOf(S.housing) || {}).name || 'Animals')) : (PANEL_TITLE[S.panel] || 'Garden'));
    $('level').innerHTML = 'Gardening <b class="st">' + (p.level || 1) + '</b><div class="bar"><div style="width:' + pc + '%"></div></div>' + (p.xpToNext > 0 ? Math.floor(p.xp) + ' / ' + Math.round(p.xpToNext) + ' XP' : 'max level');
    var c = S.st.can, w = Math.round(c.water * 10) / 10;
    var se = S.st.season || {};
    $('money').innerHTML = (se.active ? '<span class="dim">' + esc((se.now || '').charAt(0).toUpperCase() + (se.now || '').slice(1)) + '</span> &nbsp; ' : '') + '<span class="water">Watering can <span class="prog"><span class="fill" style="width:' + Math.round(100 * c.water / c.capacity) + '%"></span></span> <b>' + w + '</b> / ' + c.capacity + '</span>';
  }

  // tabs exist only in the garden shed overview; plot areas without plots in the world get no tab
  function visibleTabs() { return OVERVIEW_TABS.filter(function (t) { return !PLOT_AREAS[t.id] || area(t.id).total > 0; }); }
  function renderTabs() {
    var el = $('tabs');
    if (benchCraft()) {
      el.style.display = '';
      el.innerHTML = BENCH_TABS.map(function (t) {
        var j = t.id === 'refine' ? benchCraft().job : t.id === 'custom' ? benchCraft().forge : null;
        return '<div class="tab' + (S.bench === t.id ? ' sel' : '') + '" data-btab="' + t.id + '">' + t.name + (j ? ' · ' + Math.round(j.progress * 100) + '%' : '') + '</div>';
      }).join('');
      on('[data-btab]', 'click', function () { benchTab(this.getAttribute('data-btab')); });
      return;
    }
    if (S.panel !== 'overview') { el.innerHTML = ''; el.style.display = 'none'; return; }
    el.style.display = '';
    var h = '';
    visibleTabs().forEach(function (t) {
      var extra = '';
      if (PLOT_AREAS[t.id]) {
        var a = area(t.id), ripe = plotsOf(t.id).filter(function (p) { return p.ripe; }).length;
        extra = ' ' + a.unlocked + '/' + a.total + (ripe ? ' · ' + ripe + ' ripe' : '');
      } else if (isBuildTab(t.id) && buildReady(t.id)) extra = ' · ' + buildReady(t.id);
      h += '<div class="tab' + (S.tab === t.id ? ' sel' : '') + '" data-tab="' + t.id + '">' + esc(t.name + extra) + '</div>';
    });
    el.innerHTML = h;
    on('[data-tab]', 'click', function () { setTab(this.getAttribute('data-tab')); });
  }

  function badges(p) {
    var b = '';
    if ((p.slotted ? !p.plantings : !p.crop) || p.withered) return b;
    if (!p.ripe) b += p.needsWater ? '<span class="badge dry">dry</span>' : '<span class="badge wet">moist</span>';
    (p.problems || []).forEach(function (pr) { b += '<span class="badge prob">' + esc(pr.name.toLowerCase()) + '</span>'; });
    if (p.fertiliser || (p.slotted && p.growingSlots && !p.fertilisable)) b += '<span class="badge fert">fertilised</span>';
    if (!(p.problems || []).length && !p.needsWater && !p.ripe) b += '<span class="badge good">healthy</span>';
    return b;
  }

  // overview (garden shed): status of all plots of one area; A opens the bed panel of the selected plot
  function renderPlots() {
    var list = plotsOf(S.tab), a = area(S.tab), h = '';
    S.plotIdx = clamp(S.plotIdx, 0, Math.max(0, list.length - 1));
    h += '<div class="col" style="flex:1 1 50vw"><div class="colhead">' + esc(a.name || '') + ' · ' + a.unlocked + ' of ' + a.total + ' in use · up to ' + a.capacity + ' plant' + (a.capacity > 1 ? 's' : '') + ' each</div><div class="list" id="plotList">';
    if (!list.length) h += '<div class="row off"><span class="grow">' + (S.st.worldReady ? 'No plots here.' : 'Garden world not found (deliciousinskyrim.esp without the garden).') + '</span></div>';
    list.forEach(function (p, i) {
      var sel = i === S.plotIdx, name, meta = '', t = plotTitle(p);
      if (p.locked) { name = '<span class="dim">' + t + '</span>'; meta = '<span class="lock">🔒 ' + esc(a.next || 'garden upgrade') + '</span>'; }
      else if (!p.built && p.buildingHours != null) { name = '<span class="dim">' + t + ' - under construction</span>'; meta = '<span class="dim">ready in ' + left(p.buildingLeftH != null ? p.buildingLeftH : p.buildingHours) + '</span>'; }
      else if (!p.built) { name = '<span class="dim">' + t + ' - build site</span>'; meta = (S.st.player.level || 1) < p.siteLevel ? '<span class="lock">🔒 Gardening ' + p.siteLevel + '</span>' : ''; }
      else if (p.slotted) {
        var used = bedSlots(p).filter(function (s) { return s.crop; }), names = [];
        used.forEach(function (s) { if (names.indexOf(s.cropName) < 0) names.push(s.cropName); });
        name = t + (used.length ? ' · ' + esc(names.slice(0, 3).join(', ')) + (names.length > 3 ? ' +' + (names.length - 3) : '') : ' <span class="dim">- free</span>') + (p.freeSlots && used.length ? ' <span class="dim">(' + p.freeSlots + ' free)</span>' : '');
        meta = p.withered ? '<span class="bad">withered</span>' : p.ripeSlots ? '<span class="ok">' + p.ripeSlots + ' ripe</span>' : used.length ? '<span class="dim">' + p.livingSlots + ' growing</span>' : '';
      }
      else if (!p.crop) { name = t + ' <span class="dim">- free</span>'; }
      else {
        name = t + ' · ' + esc(p.cropName) + ' ' + pips(p.seedStar) + ' <span class="dim">×' + p.plants + (p.plants < p.plantsStart ? '/' + p.plantsStart : '') + '</span>';
        meta = p.withered ? '<span class="bad">withered</span>' : '<span class="prog' + (p.ripe ? ' ripe' : '') + '"><span class="fill" style="width:' + Math.round(p.progress * 100) + '%"></span></span> ' +
          (p.ripe ? '<span class="ok">ripe</span>' : esc(STAGE_NAME[p.stage] || p.stage));
      }
      h += '<div class="row' + (sel ? ' sel' : '') + (p.locked ? ' off' : '') + '" data-plot="' + i + '"><span class="grow">' + name + badges(p) + '</span><span class="meta">' + meta + '</span></div>';
    });
    h += '</div></div>';
    var p = list[S.plotIdx];
    h += '<div class="col" style="flex:0 0 33vw"><div class="detail scroll" id="detail" style="flex:1">' + plotDetail(p, a) + (p && !p.locked ? '<div class="facts" style="padding-left:0">A / Enter: work on this ' + (p.built ? 'bed' : 'build site') + '. At the bed itself you get the same menu.</div>' : '') + '</div></div>';
    $('main').innerHTML = h;
    on('[data-plot]', 'click', function () { var i = +this.getAttribute('data-plot'); if (S.plotIdx === i) openBed(i, true); else { S.plotIdx = i; sound('select'); render(); } });
    var el = document.querySelector('#plotList .row.sel'); if (el) el.scrollIntoView({ block: 'nearest' });
  }

  // one bed: status + info area on the left, grouped actions on the right
  function renderBed() {
    var p = curPlot(), a = area(S.tab), rows = bedRows(p);
    S.bedRow = clamp(S.bedRow, 0, Math.max(0, rows.length - 1));
    var r = rows[S.bedRow], info = '';
    if (r && r.act) info = '<div class="infobox"><div class="ihead">' + esc(r.act.label) + '</div>' + (r.act.info || '') + (r.act.dis && r.act.why ? '<div class="sub bad">' + esc(r.act.why) + '</div>' : '') + '</div>';
    else if (r && r.hdr) info = '<div class="infobox"><div class="sub dim">' + (r.open ? 'A or ◀ closes' : 'A or ▶ opens') + ' this group.</div></div>';
    var h = '<div class="col" style="flex:1 1 48vw"><div class="detail scroll" id="detail" style="flex:1">' + plotDetail(p, a) + info + '</div></div>';
    h += '<div class="col" style="flex:0 0 30vw"><div class="colhead">What to do</div><div class="list" id="bedList">';
    if (!rows.length) h += '<div class="row off"><span class="grow">' + (p && !p.built && p.buildingHours != null ? 'Under construction - ready in ' + left(p.buildingLeftH != null ? p.buildingLeftH : p.buildingHours) + '.' : p && p.locked ? 'Expand the garden first (Architect\'s Table).' : 'Nothing to do here right now.') + '</span></div>';
    rows.forEach(function (x, i) {
      var sel = i === S.bedRow;
      if (x.hdr) h += '<div class="grp' + (sel ? ' sel' : '') + '" data-bedrow="' + i + '"><span class="tw">' + (x.open ? '▾' : '▸') + '</span>' + esc(x.g.name) + ' <span class="dim">(' + x.g.acts.length + ')</span></div>';
      else h += '<div class="act' + (x.ind ? ' ind' : '') + (sel ? ' sel' : '') + (x.act.dis ? ' dis' : '') + '" data-bedrow="' + i + '"><span class="grow">' + esc(x.act.label) + '</span>' + (x.act.dis ? '<span class="meta">✗</span>' : '') + '</div>';
    });
    h += '</div></div>';
    $('main').innerHTML = h;
    on('[data-bedrow]', 'click', function () { var i = +this.getAttribute('data-bedrow'); if (S.bedRow === i) bedAccept(); else { S.bedRow = i; sound('select'); render(); } });
    var el = document.querySelector('#bedList .sel'); if (el) el.scrollIntoView({ block: 'nearest' });
  }

  function plotDetail(p, a) {
    if (!p) return '<div class="sub">No plot.</div>';
    var h = '<h2>' + plotTitle(p) + '</h2>';
    if (p.locked) return h + '<div class="sub lock">🔒 Expand the garden first: ' + esc(a.next || 'a garden upgrade') + ' (Architect\'s Table)</div>';
    if (!p.built && p.buildingHours != null) return h + '<div class="sub">Under construction - ready in ' + left(p.buildingLeftH != null ? p.buildingLeftH : p.buildingHours) + '. You get a message when it is finished.</div>';
    if (!p.built) return h + '<div class="sub">Build site for a ' + (p.area === 'orchard' ? 'fruit tree plot' : p.area === 'field' ? 'grain field' : 'new bed') + '.</div>';
    if (p.border) h += '<div class="sub dim">Border: ' + esc(borderName(p.border)) + (p.borderBonus ? ' (' + esc(p.borderBonus) + ')' : '') + ' · ' + esc(p.soilName || 'Plain Soil') + '</div>';
    if (p.slotted) return h + slotDetail(p);
    if (!p.crop) return h + '<div class="sub">Free - up to ' + a.capacity + ' plant' + (a.capacity > 1 ? 's' : '') + '.</div>';
    var c = crop(p.crop);
    h += '<div class="sub">' + esc(p.cropName) + ' · seeds ' + pips(p.seedStar) + ' · ' + p.plants + ' plant' + (p.plants !== 1 ? 's' : '') + (p.plants < p.plantsStart ? ' <span class="bad">(' + (p.plantsStart - p.plants) + ' died)</span>' : '') + '</div>';
    if (p.withered) return h + '<div class="sub bad">All plants have withered.</div>';
    h += '<hr><div class="kv"><span>Stage</span><span>' + esc(STAGE_NAME[p.stage] || p.stage) + ' · ' + pct(p.progress) + (p.dormant ? ' · <span class="lock">resting (out of season)</span>' : '') + '</span></div>';
    if (p.frost) h += '<div class="kv"><span>Frost</span><span class="bad">the plants are freezing - harvest or clear them</span></div>';
    if (!p.ripe) h += p.timing ? timingRows(p) : '<div class="kv"><span>Ripe in</span><span>about ' + hours(p.hoursLeft) + (p.needsWater ? ' (slower while dry)' : '') + '</span></div>';
    h += '<div class="kv"><span>Soil</span><span>' + (p.ripe ? '-' : (p.needsWater ? '<span class="bad">dry</span>' : '<span class="ok">moist</span>') + ' · ' + pct(p.moisture) + ' left') + '</span></div>';
    h += '<div class="kv"><span>Fertiliser</span><span>' + (p.fertiliser ? esc((fert(p.fertiliser) || {}).name || p.fertiliser) : '<span class="dim">none</span>') + '</span></div>';
    var pr = p.problems || [];
    h += '<div class="kv"><span>Health</span><span>' + (pr.length ? pr.map(function (x) { return '<span class="bad">' + esc(x.name) + '</span>'; }).join(', ') : '<span class="ok">healthy</span>') + '</span></div>';
    if (c && c.maxHarvests !== 1) h += '<div class="kv"><span>Harvests</span><span>' + (p.harvestsDone || 0) + (c.maxHarvests === 0 ? ' · regrows' : ' of ' + c.maxHarvests) + '</span></div>';
    h += '<div class="kv"><span>Expected</span><span>' + expectedStars(p.mu) + '</span></div>';
    return h;
  }
  // bed with slots: soil/health for the bed + a 3 x 2 slot grid
  function slotDetail(p) {
    var h = '';
    if (p.plantings) {
      h += '<div class="kv"><span>Soil</span><span>' + (p.growingSlots ? (p.needsWater ? '<span class="bad">dry</span>' : '<span class="ok">moist</span>') + ' · ' + pct(p.moisture) + ' left' : '-') + '</span></div>';
      var pr = p.problems || [];
      h += '<div class="kv"><span>Health</span><span>' + (pr.length ? pr.map(function (x) { return '<span class="bad">' + esc(x.name) + '</span>'; }).join(', ') : '<span class="ok">healthy</span>') + '</span></div>';
    }
    h += '<div class="slotgrid">';
    var sl = p.slots || [], selSlot = (S.slotView && S.slotView.slot != null) ? S.slotView.slot : -1, r = bedRows(p)[S.bedRow];
    if (r && r.act && r.act.id === 'slot') selSlot = r.act.slot;
    for (var k = 0; k < sl.length; k++) {
      var s = sl[k];
      if (s.partOf != null) continue;
      var span = s.crop ? (s.size || 1) : 1, cls = 'slot' + (span === 2 ? ' w2' : span >= 4 ? ' w2 h2' : '') + (k === selSlot ? ' sel' : '') + (s.ripe ? ' ripe' : '') + (!s.crop ? ' free' : '');
      h += '<div class="' + cls + '"><div class="sn">' + esc(slotLabel(p, s)) + '</div>' + (s.crop ? '<div class="sc">' + esc(s.cropName) + ' ' + starLbl(s.seedStar) + '</div><div class="ss">' + slotState(s) + '</div>' + (timingShort(s) ? '<div class="ss dim">' + esc(timingShort(s)) + '</div>' : '') : '<div class="ss">free</div>') + '</div>';
    }
    h += '</div>';
    return h;
  }
  // compact quality line instead of five bars: the two most likely stars
  function expectedStars(mu) {
    var d = normalDist(mu, S.st.tuning.sigma), idx = [0, 1, 2, 3, 4].sort(function (a, b) { return d[b] - d[a]; });
    return idx.slice(0, 2).map(function (i) { return STAR + (i + 1) + ' ' + Math.round(d[i] * 100) + '%'; }).join(' · ');
  }

  // build site of one station upgrade: only this building
  function siteUpgrade() { var u = S.st.upgrades || []; for (var i = 0; i < u.length; i++) if (u[i].id === S.site) return u[i]; return null; }
  function renderSite() {
    var u = siteUpgrade(), h = '<div class="col" style="flex:1 1 52vw"><div class="detail scroll" style="flex:1">';
    if (!u) h += '<h2>Build site</h2><div class="sub">Unknown building.</div>';
    else {
      h += '<h2>' + esc(u.name) + '</h2>' + (u.effects ? '<div class="sub">' + esc(u.effects) + '</div>' : '') + '<hr>';
      h += u.owned ? '<div class="sub ok">Built.</div>' : costHtml({ materials: u.materials, gold: u.gold, reputation: u.reputation }) + (u.reason ? '<div class="sub bad">' + esc(u.reason) + '</div>' : '');
    }
    h += '</div></div><div class="col" style="flex:0 0 26vw;justify-content:flex-end"><div id="cookbtn" class="sel' + (u && !u.owned && !u.reason ? '' : ' dis') + '" data-sbuy="1">BUILD</div></div>';
    $('main').innerHTML = h;
    on('[data-sbuy]', 'click', function () { buySite(); });
  }
  function buySite() {
    var u = siteUpgrade();
    if (!u || u.owned) { sound('error'); return; }
    if (u.reason) { sound('error'); toast(u.reason); return; }
    send('upgrade', { upgrade: u.id }, true);
  }

  // ---- stone terrace of the work yard (12.12.2026): one row per stone, right side = bonus, cost and what would no longer fit
  function terraceStones() { return (S.st.terrace || {}).stones || []; }
  function renderTerrace() {
    var rows = terraceStones(), R = S.terrace; R.row = clamp(R.row, 0, Math.max(0, rows.length - 1));
    var x = rows[R.row], h = '<div class="col" style="flex:1 1 46vw"><div class="colhead">Stone of the terrace</div><div class="scroll" style="flex:1">';
    rows.forEach(function (r, i) {
      h += '<div class="row' + (i === R.row ? ' sel' : '') + '" data-trow="' + i + '"><span class="grow">' + esc(r.name) + '<span class="dim"> · ' + esc(r.text) + '</span></span><span class="meta">' + (r.current ? 'in use' : r.owned ? 'unlocked' : '') + '</span></div>';
    });
    h += '</div></div><div class="col" style="flex:0 0 32vw"><div class="detail">';
    if (x) {
      h += '<h2>' + esc(x.name) + '</h2><div class="sub ok">' + esc(x.text) + '</div><hr>';
      h += x.current ? '<div class="sub">The terrace is made of this stone.</div>' : x.owned ? '<div class="sub">Already unlocked - changing is free.</div>' : costHtml(x.cost);
      if (!x.current && x.reason) h += '<div class="sub bad">' + esc(x.reason) + '</div>';
      if (x.lost > 0) h += '<div class="sub bad">Careful: ' + x.lost + ' stored item(s) no longer fit with this stone and will be lost.</div>';
    }
    h += '</div><div id="cookbtn" class="sel' + (x && !x.current && !x.reason ? '' : ' dis') + '" data-tgo="1">' + (x && x.lost > 0 && R.sure === x.id ? 'YES, CHANGE IT' : 'USE THIS STONE') + '</div></div>';
    $('main').innerHTML = h;
    on('[data-trow]', 'click', function () { R.row = +this.getAttribute('data-trow'); R.sure = ''; render(); });
    on('[data-tgo]', 'click', function () { terraceGo(); });
  }
  function terraceGo() {
    var x = terraceStones()[S.terrace.row];
    if (!x || x.current) { sound('error'); return; }
    if (x.reason) { sound('error'); toast(x.reason); return; }
    if (x.lost > 0 && S.terrace.sure !== x.id) { S.terrace.sure = x.id; sound('select'); toast(x.lost + ' stored item(s) will be lost. Press again to change the stone.'); render(); return; }
    S.terrace.sure = ''; send('terrace', { stone: x.id }, true);
  }

  function seedRows() {
    return (S.st.crops || []).filter(function (c) { return total(c.produceStock) > 0; });
  }

  function renderSeeds() {
    var t = S.st.seedTable, rows = seedRows(), h = '<div class="col" style="flex:1 1 52vw"><div class="colhead">Seed Table · ' + t['in'] + ' produce of one star → ' + t.out + ' seeds of that star (greenhouse plants ' + t.outExotic + ')</div>';
    if (!t.unlocked) h += '<div class="list"><div class="row off"><span class="grow">Build the Seed Table (garden upgrade) to turn your best produce into seeds.</span></div></div>';
    else {
      S.seeds.row = clamp(S.seeds.row, 0, Math.max(0, rows.length - 1));
      h += '<div class="gridg head"><span>Produce</span>'; for (var s = 1; s <= 5; s++) h += '<span class="c">' + STAR + s + '</span>'; h += '<span class="t">seeds</span></div><div class="list" id="seedList">';
      if (!rows.length) h += '<div class="row off"><span class="grow">No garden produce in the pantry.</span></div>';
      rows.forEach(function (c, i) {
        var sel = i === S.seeds.row && S.seeds.focus === 0;
        h += '<div class="gridg' + (sel ? ' sel' : '') + '" data-srow="' + i + '"><span>' + ico('ingredients', c.produce) + esc(c.produceName) + '</span>';
        for (var k = 1; k <= 5; k++) h += '<span class="c' + (c.produceStock[k - 1] ? '' : ' z') + (sel && S.seeds.star === k ? ' cur' : '') + '" data-srow="' + i + '" data-sstar="' + k + '">' + (c.produceStock[k - 1] || '–') + '</span>';
        h += '<span class="t">' + total(c.seeds) + '</span></div>';
      });
      h += '</div>';
    }
    h += '</div>';
    var c = rows[S.seeds.row], max = c ? Math.floor((c.produceStock[S.seeds.star - 1] || 0) / t['in']) : 0;
    S.seeds.batches = clamp(S.seeds.batches, 1, Math.max(1, max));
    h += '<div class="col" style="flex:0 0 30vw"><div class="detail">' + (c ? '<h2>' + esc(c.seedName) + '</h2><div class="sub">Use ' + (t['in'] * S.seeds.batches) + ' × ' + esc(c.produceName) + ' ' + STAR + S.seeds.star + '</div><div class="sub">Get ' + ((c.plot === 'greenhouse' ? t.outExotic : t.out) * S.seeds.batches) + ' seeds ' + STAR + S.seeds.star + '</div>' : '<div class="sub">Choose produce.</div>') + '</div>';
    h += '<div class="ctl' + (S.seeds.focus === 1 ? ' sel' : '') + '" data-sctl="1"><span class="lbl">Batches</span><span class="arrow" data-sb="-1">◀</span><span class="qty">' + S.seeds.batches + '</span><span class="arrow" data-sb="1">▶</span><span class="dim">(max ' + max + ')</span></div>';
    h += '<div id="cookbtn" class="' + (S.seeds.focus === 2 ? 'sel' : '') + (t.unlocked && max > 0 ? '' : ' dis') + '" data-sctl="2">MAKE SEEDS</div></div>';
    $('main').innerHTML = h;
    on('[data-srow]', 'click', function () { S.seeds.row = +this.getAttribute('data-srow'); var st = this.getAttribute('data-sstar'); if (st) S.seeds.star = +st; S.seeds.focus = 0; render(); });
    on('[data-sb]', 'click', function (e) { e.stopPropagation(); S.seeds.batches += +this.getAttribute('data-sb'); render(); });
    on('[data-sctl]', 'click', function () { S.seeds.focus = +this.getAttribute('data-sctl'); if (S.seeds.focus === 2) makeSeeds(); else render(); });
  }

  function renderCompost() {
    var c = S.st.compost, rows = c.sources || [], h = '<div class="col" style="flex:1 1 52vw"><div class="colhead">Compost Heap · 2 Burnt Leftovers or 3 one-star vegetables, fruit or herbs → 1 Compost (' + c.hours + ' h)</div><div class="list">';
    if (!c.unlocked) h += '<div class="row off"><span class="grow">Build the Compost Heap (garden upgrade) first.</span></div>';
    else {
      S.compost.row = clamp(S.compost.row, 0, Math.max(0, rows.length - 1));
      rows.forEach(function (r, i) { h += '<div class="row' + (i === S.compost.row ? ' sel' : '') + (r.have < r.per ? ' off' : '') + '" data-crow="' + i + '"><span class="grow">' + esc(r.name) + (r.id === 'burnt_leftovers' ? '' : ' ' + STAR + '1') + '</span><span class="meta">have ' + r.have + ' · ' + r.per + ' per compost</span></div>'; });
    }
    var rot = 0, fin = c.have; (c.batches || []).forEach(function (b) { if (b.readyInHours > 0) rot += b.qty; else fin += b.qty; });
    var gauge = function (lab, n, col) { return '<div class="distrow"><span class="lab" style="width:9vw">' + lab + '</span><div class="bar"><div class="fill" style="width:' + Math.min(100, n * 10) + '%;background:' + col + '"></div></div><span class="pc">' + n + '</span></div>'; };
    h += '</div></div><div class="col" style="flex:0 0 30vw"><div class="detail"><h2>Compost</h2>' + gauge('Left: rotting', rot, '#8a7a3c') + gauge('Right: finished', fin, '#6b4a30') + '<div class="sub">In the pantry: ' + c.have + '</div>';
    (c.batches || []).forEach(function (b) { h += '<div class="sub">' + b.qty + ' rotting · ' + (b.readyInHours > 0 ? 'ready in ' + hours(b.readyInHours) : '<span class="ok">ready (moves to the pantry when there is room)</span>') + '</div>'; });
    h += '<div class="facts">Fertilised beds: +' + ((fert('compost') || {}).qualityBonus || 0.25) + ' quality and ×' + ((fert('compost') || {}).yieldMult || 1.15) + ' yield. Compost also treats blight.</div></div>';
    var r = rows[S.compost.row], max = r ? Math.floor(r.have / r.per) : 0;
    S.compost.batches = clamp(S.compost.batches, 1, Math.max(1, max));
    h += '<div class="ctl"><span class="lbl">Amount</span><span class="arrow" data-cb="-1">◀</span><span class="qty">' + S.compost.batches + '</span><span class="arrow" data-cb="1">▶</span><span class="dim">(max ' + max + ')</span></div>';
    h += '<div id="cookbtn" class="sel' + (c.unlocked && max > 0 ? '' : ' dis') + '" data-cmake="1">MAKE COMPOST</div></div>';
    $('main').innerHTML = h;
    on('[data-crow]', 'click', function () { S.compost.row = +this.getAttribute('data-crow'); render(); });
    on('[data-cb]', 'click', function () { S.compost.batches += +this.getAttribute('data-cb'); render(); });
    on('[data-cmake]', 'click', function () { makeCompost(); });
  }

  // ---- animals (husbandry, 11.12.2026 DESIGN/25): one panel per stable (S.housing = stable nearest to the station), or the drover's cart
  function H() { return S.st.husbandry || {}; }
  function stableOf(id) { var r = null; (H().stables || []).forEach(function (x) { if (x.id === id) r = x; }); return r; }
  function rep(n) { return n + ' gold'; }
  function collectLabel(st) { return st && st.id === 'barn' ? 'Milk the cows' : st && st.id === 'goat_pen' ? 'Milk the goats' : st && st.id === 'apiary' ? 'Take the honey' : st && st.id === 'hutch' ? 'Muck out the hutch' : "Collect today's produce"; }
  function animalRows() {
    var h = H(), rows = [];
    if (S.housing === 'drover') {
      var d = h.drover || {};
      if (!d.present) rows.push({ kind: 'info', text: 'Brannoc is not here today. He comes by every few days.' });
      (d.offers || []).forEach(function (o) { rows.push({ kind: 'offer', o: o }); });
      return rows;
    }
    var st = stableOf(S.housing);
    if (!st) { rows.push({ kind: 'info', text: 'No stable here.' }); return rows; }
    if (!st.built) { rows.push({ kind: 'info', text: 'Build the ' + st.upgradeName + ' first (its build site along the south fence).' }); return rows; }
    rows.push({ kind: 'collect', st: st });
    if (st.id !== 'apiary') rows.push({ kind: 'feed', st: st });   // always (also before the first animal arrives)
    if ((st.treats || []).length) rows.push({ kind: 'treat', st: st });
    if (st.canOrder !== false) rows.push({ kind: 'order', st: st });   // 13.12.: not for rabbits (caught in the forest)
    else rows.push({ kind: 'info', text: 'Rabbits cannot be bought - catch them in the forest. Get close and press Activate.' });
    if (h.droverPresent) rows.push({ kind: 'info', text: 'Brannoc the drover is at the garden today - visit his cart.' });
    (h.animals || []).forEach(function (a) { if (a.housing === S.housing) rows.push({ kind: 'animal', a: a }); });
    (h.orders || []).forEach(function (o) { if (o.housing === S.housing) rows.push({ kind: 'pending', o: o }); });
    if ((h.memorial || []).length) rows.push({ kind: 'memorial' });
    return rows;
  }
  function animalActions(r) {
    if (!r) return [];
    var h = H(), acts = [];
    if (r.kind === 'collect') acts.push({ id: 'collect', label: collectLabel(r.st), meta: r.st.basketTotal + ' waiting', dis: !r.st.basketTotal });
    else if (r.kind === 'feed') {
      acts.push({ id: 'fill', mode: 'cheap', label: 'Fill: cheapest feed first', meta: ((h.feed || {}).have || 0) + ' ' + ((h.feed || {}).name || 'feed') + ' in the pantry', dis: !(h.feed || {}).have });
      acts.push({ id: 'fill', mode: 'best', label: 'Fill: best feed first', meta: '', dis: !(h.feed || {}).have });
      if (r.st.slop) acts.push({ id: 'fill', mode: 'slop', label: 'Fill with leftovers (slop)', meta: 'counts as one-star feed' });
    } else if (r.kind === 'treat') {
      (r.st.treats || []).forEach(function (t) {
        acts.push({ id: 'treat', item: t.id, label: (t.dungeon ? '✦ ' : '') + t.name + (t.qty > 1 ? ' ×' + t.qty : ''), meta: t.have + ' in the pantry' + (t.minStar > 1 ? ' (' + t.minStar + STAR + '+)' : ''), dis: r.st.treatToday || t.have < t.qty, why: r.st.treatToday ? 'They already had a treat today.' : 'Not enough in the pantry.' });
      });
    } else if (r.kind === 'order') {
      (h.shop || []).forEach(function (o) { if (o.housing === S.housing) acts.push({ id: 'order', type: o.id, sex: o.sex, label: 'Order a ' + o.name, meta: rep(o.price) + (o.mats || []).map(function (m) { return ' + ' + m.qty + ' ' + m.name; }).join(''), dis: !!o.reason, why: o.reason }); });
    } else if (r.kind === 'offer') {
      acts.push({ id: 'droverbuy', label: 'Buy ' + r.o.name, meta: rep(r.o.price), dis: !!r.o.reason, why: r.o.reason });
    } else if (r.kind === 'animal') {
      var a = r.a;
      (a.partners || []).forEach(function (p) {
        var m = (p.rareChance != null ? (p.rareChance + '% ' + (a.rareName || 'rare') + ' · ') : '') + Array(p.grade + 1).join(STAR);
        acts.push({ id: 'breed', partner: p.uid, label: 'Breed with ' + p.name + (p.legendary ? ' ✦' : ''), meta: m, dis: !p.ok, why: p.name + ' is not in the mood (or went hungry).' });
      });
      if (a.genetics && (a.nameIdeas || []).length) {
        var ideas = a.nameIdeas, k = (S.nameIdx[a.uid] || 0) % ideas.length;
        acts.push({ id: 'rename', name: ideas[k], label: 'Rename to "' + ideas[k] + '"', meta: '' });
        if (ideas.length > 1) acts.push({ id: 'nextname', label: 'Other name idea', meta: (k + 1) + ' / ' + ideas.length });
      }
      if (a.hasRation && !a.young) acts.push({ id: 'ration', label: a.ration ? 'Normal feed' : 'Fattening ration', meta: a.ration ? 'eats less, fattens slower' : 'more feed, fattens faster' });
      if (h.droverPresent) acts.push({ id: 'sell', label: 'Sell to the drover', meta: a.sellGold + ' gold' });
      if (a.ill) acts.push({ id: 'cureAnimal', label: 'Give medicine: ' + a.medicineName, meta: a.medicineHave ? a.medicineHave + ' in the pantry' : 'make it in the kitchen', dis: !a.medicineHave, why: 'You need ' + a.medicineName + ' - make it in the kitchen.' });
      if (a.meatName) acts.push({ id: 'slaughter', label: 'Bring to the butcher', meta: a.canSlaughter ? '≈' + a.meatNow + ' ' + a.meatName + ' ' + STAR + a.meatStar : '', dis: !a.canSlaughter, why: a.butcherReason });
    }
    return acts;
  }
  function moodBar(v) { return '<span class="prog' + (v >= 65 ? ' ripe' : '') + '"><span class="fill" style="width:' + Math.round(v) + '%"></span></span>'; }
  // 13.12. (user): portraits (pigs: every coat / build has its own picture, rendered from the in-game model); no picture = text only
  // 27.12.2026 Codex ingredient icons for the crops (icons/ingredients/<produce id>.png); a missing file hides itself
  function ico(kind, id, cls) { return id ? '<img class="ico' + (cls ? ' ' + cls : '') + '" src="icons/' + kind + '/' + esc(id) + '.png" alt="" onerror="this.style.display=\'none\'">' : ''; }
  function portrait(a, cls) { return a.portrait ? '<img class="' + cls + '" src="animals/' + esc(a.portrait) + '.png" onerror="this.style.display=\'none\'" alt="">' : ''; }
  function talentRows(t) { return (t || []).map(function (x) { return '<div class="kv"><span class="talent">' + esc(x.name) + ' ' + esc(x.roman) + '</span><span>' + esc(x.text) + '</span></div>'; }).join(''); }
  function talentBadges(t) { return (t || []).map(function (x) { return '<span class="badge talent">' + esc(x.short) + ' ' + esc(x.roman) + '</span>'; }).join(''); }
  // before pairing: what the young can inherit (13.12.)
  function pairDetail(a, p) {
    var d = '<h2>' + esc(a.name) + ' × ' + esc(p.name) + '</h2><div class="sub">What each young one can inherit</div><hr>';
    d += '<div class="kv"><span>Parents</span><span>' + pips(a.grade) + ' and ' + pips(p.grade) + '</span></div>';
    if (p.rareChance != null) d += '<div class="kv"><span>' + esc(a.rareName || 'Rare line') + '</span><span>' + p.rareChance + '%</span></div><div class="kv"><span>Sun line</span><span>' + p.sunChance + '%</span></div>';
    d += '<div class="sub" style="margin-top:.6em">Talents</div>';
    d += (p.talents || []).length ? p.talents.map(function (t) { return '<div class="kv"><span class="talent">' + esc(t.name) + '</span><span>' + esc(t.text) + '</span></div>'; }).join('') : '<div class="facts">Neither of them has a talent yet.</div>';
    return d + '<div class="facts">An animal has up to three talents, the strongest ones win. Two parents with the same talent and level can raise it by one, up to V. Now and then a young one brings a talent of its own.</div>';
  }
  // 13.12. (user: a bull with "Honey Milk"?): males of the milk / egg lines only pass the line on
  function sire(a) { return a.sex === 'm' && a.type !== 'pig'; }
  function rareLabel(a) { return esc(a.rareName) + (sire(a) ? ' bloodline' : ''); }
  function animalDetail(a) {
    var d = portrait(a, 'aport') + '<h2' + (a.legendary ? ' class="legend"' : '') + '>' + esc(a.displayName || a.name) + '</h2><div class="sub">' + esc(a.typeName) + (a.genetics ? ' · ' + (a.sex === 'm' ? '♂' : '♀') : '') + ' · ' + a.ageDays + ' days old' + (a.generation > 1 ? ' · generation ' + a.generation : '') + (a.pedigree ? ' · pedigree' : '') + '</div><hr>';
    if (a.genetics) d += '<div class="kv"><span>Grade</span><span>' + pips(a.grade) + '</span></div>';
    d += '<div class="kv"><span>Mood</span><span>' + moodBar(a.happy) + ' ' + esc(a.mood) + ' (' + a.happy + ')</span></div>';
    if (a.moodText) d += '<div class="kv"><span></span><span class="' + (a.happy < 60 ? 'bad' : 'dim') + '">' + esc(a.moodText) + '</span></div>';
    if (a.young) d += '<div class="kv"><span>Growing up</span><span>adult in ' + hours(a.adultInHours) + '</span></div>';
    if (a.eats && !a.young) d += '<div class="kv"><span>Fattening</span><span>' + a.fatten + ' / ' + a.maxFatten + (a.meatName ? ' · ready at ' + a.slaughterFatten : '') + '</span></div>';
    if (a.meatName && !a.young) d += '<div class="kv"><span>Butcher</span><span>' + (a.drops || []).map(function (x) { return '≈' + x.now + ' ' + esc(x.name); }).join(', ') + ' ' + pips(a.meatStar) + '</span></div>';
    if (a.productName || (a.extras || []).length) d += '<div class="kv"><span>Basket</span><span>' + total(a.basket) + (a.productName ? ' ' + esc(a.productName) : '') + (a.extras || []).map(function (x) { return ', ' + x.n + ' ' + esc(x.name); }).join('') + '</span></div>';
    if (a.produce) d += '<div class="kv"><span>All in all</span><span>' + a.produce + ' collected</span></div>';
    if (a.maxDays) d += '<div class="kv"><span>Age</span><span>' + a.ageDays + ' of usually ' + a.oldDays + '–' + a.maxDays + ' days' + (a.lifeStage === 'old' ? ' · <span class="bad">old - meat loses quality</span>' : a.lifeStage === 'getting on' ? ' · <span class="bad">getting on - meat a little less fine</span>' : a.lifeStage === 'prime' ? ' · <span class="ok">in its prime</span>' : '') + '</span></div>';
    if (a.ill) d += '<div class="kv"><span>Health</span><span><span class="bad">' + esc(a.illName) + ' for ' + a.illDays + ' d</span> · needs ' + esc(a.medicineName) + '</span></div>';
    else if (a.old) d += '<div class="kv"><span>Health</span><span><span class="bad">old</span> · gives less, no more young</span></div>';
    d += '<div class="kv"><span>Fed</span><span>' + (a.hungryRecent ? '<span class="bad">went hungry recently</span>' : '<span class="ok">well fed</span>') + (a.coldDays ? ' · <span class="bad">cold ' + a.coldDays + ' d</span>' : '') + '</span></div>';
    if (a.expecting) d += '<div class="kv"><span>Expecting</span><span>' + (a.waitingRoom ? '<span class="bad">due - needs a free place in the stable</span>' : 'in ' + hours(a.dueInHours)) + '</span></div>';
    else if (a.genetics && a.sex === 'f' && a.breedWhy) d += '<div class="kv"><span>Breeding</span><span class="dim">' + esc(a.breedWhy) + '</span></div>';
    if (a.mother || a.father) d += '<div class="kv"><span>Parents</span><span>' + esc(a.mother || '?') + ' × ' + esc(a.father || '?') + '</span></div>';
    if (a.genetics) d += '<div class="sub" style="margin-top:.6em">Talents</div>' + (talentRows(a.talents) || '<div class="kv"><span class="dim">none yet</span></div>');
    if ((a.genes || []).length) {
      d += '<div class="sub" style="margin-top:.6em">Bloodline</div>';
      if (a.rare && sire(a)) d += '<div class="facts">He gives no ' + esc(a.rareName) + ' himself, but his daughters can inherit it.</div>';
      a.genes.forEach(function (g) { d += '<div class="kv"><span>' + esc(g.name) + '</span><span' + (g.text === '?' ? ' class="dim"' : g.text === 'yes' && (g.locus === 'A' || g.locus === 'S') ? ' class="ok"' : '') + '>' + esc(g.text) + (g.genotype ? ' <span class="dim">(' + esc(g.genotype) + ')</span>' : '') + '</span></div>'; });
    }
    return d;
  }
  function renderAnimals() {
    var h = H(), rows = animalRows(), A = S.animals, st = stableOf(S.housing);
    if (!S.nameIdx) S.nameIdx = {};
    A.row = clamp(A.row, 0, Math.max(0, rows.length - 1));
    var head = S.housing === 'drover' ? 'Brannoc the Drover · livestock with pedigree papers · you have ' + (h.gold || 0) + ' gold'
      : st ? esc(st.name) + (st.built ? ' · ' + st.count + ' / ' + st.capacity + (st.pending ? ' (+' + st.pending + ' ordered)' : '') + (st.id !== 'apiary' ? ' · trough ' + st.troughHave + ' / ' + st.troughCap + ' (' + st.daysLeft + ' days)' : '') : '') +
        ((h.bedding || {}).seasons && h.winter ? ' · ' + esc(h.bedding.name || 'Straw') + ': ' + (h.bedding.have || 0) : '') +
        // economy block 11.12.: pasture (paddock / meadow) - by day on the pasture, at night in the stable
        (st.pasture ? ' · ' + (st.pasture.level > 0 ? esc(st.pasture.name) + ': ' + esc(st.pasture.levelName) + ' (day ' + st.pasture.from + '-' + st.pasture.to + ' h)' : 'no pasture yet') : '') +
        ' · ' + (h.gold || 0) + ' gold' : 'Animals';
    var html = '<div class="col' + (A.col === 0 ? '' : ' inactive') + '" style="flex:1 1 50vw"><div class="colhead">' + head + '</div><div class="list" id="animalList">';
    rows.forEach(function (r, i) {
      var sel = i === A.row, name = '', meta = '', cls = '';
      if (r.kind === 'info') { name = '<span class="dim">' + esc(r.text) + '</span>'; cls = ' off'; }
      else if (r.kind === 'collect') { name = '<b>' + collectLabel(r.st) + '</b>'; meta = r.st.basketTotal ? '<span class="badge wet">' + r.st.basketTotal + ' waiting</span>' : '<span class="dim">nothing yet</span>'; }
      else if (r.kind === 'feed') { name = '<b>Fill the trough</b>'; meta = r.st.troughHave + ' / ' + r.st.troughCap + (r.st.troughHave < 1 ? ' <span class="badge dry">empty!</span>' : ''); }
      else if (r.kind === 'treat') { name = '<b>Give a treat</b>'; meta = r.st.treatToday ? '<span class="dim">done today</span>' : ''; (r.st.buffs || []).forEach(function (b) { meta += ' <span class="badge fert">' + esc(b.name) + ' ' + hours(b.hours) + '</span>'; }); }
      else if (r.kind === 'order') { name = '<b>Order livestock</b>'; meta = '<span class="dim">delivered tomorrow morning</span>'; }
      else if (r.kind === 'pending') { name = '<span class="dim">Ordered: ' + esc(r.o.name) + '</span>'; meta = 'arrives in ' + hours(r.o.inHours); cls = ' off'; }
      else if (r.kind === 'memorial') { name = '<span class="dim">In memory (' + (h.memorial || []).length + ')</span>'; }
      else if (r.kind === 'offer') { var o = r.o; name = esc(o.name) + ' <span class="dim">' + esc(o.species) + '</span>' + (o.rare ? '<span class="badge fert">' + rareLabel(o) + '</span>' : '') + talentBadges(o.talents); meta = pips(o.grade) + ' ' + rep(o.price); }
      else if (r.kind === 'animal') {
        var a = r.a;
        name = portrait(a, 'aface') + (a.legendary ? '<span class="legend">' + esc(a.displayName) + '</span>' : esc(a.name)) + ' <span class="dim">' + esc(a.typeName) + (a.genetics ? (a.sex === 'm' ? ' ♂' : ' ♀') : '') + '</span>' +
          (a.ill ? '<span class="badge dry">' + esc(a.illName.toLowerCase()) + '</span>' : a.old ? '<span class="badge dry">old</span>' : '') + (a.hungryRecent ? '<span class="badge dry">hungry</span>' : '') + (a.expecting ? '<span class="badge fert">expecting</span>' : '') + (a.rare ? '<span class="badge fert">' + rareLabel(a) + '</span>' : '') + (a.ration ? '<span class="badge fert">ration</span>' : '') + talentBadges(a.talents);
        meta = moodBar(a.happy) + ' ' + (a.genetics ? pips(a.grade) : '');
      }
      html += '<div class="row' + (sel ? ' sel' : '') + cls + '" data-arow="' + i + '"><span class="grow">' + name + '</span><span class="meta">' + meta + '</span></div>';
    });
    html += '</div></div>';
    var r = rows[A.row], d = '';
    if (!r) d = '<div class="sub">Nothing here yet.</div>';
    else if (r.kind === 'animal') d = animalDetail(r.a);
    else if (r.kind === 'offer') { d = '<h2>' + esc(r.o.name) + '</h2><div class="sub">' + esc(r.o.species) + ' · ' + (r.o.sex === 'm' ? '♂' : '♀') + ' · ' + rep(r.o.price) + ' · pedigree papers</div><hr><div class="kv"><span>Grade</span><span>' + pips(r.o.grade) + '</span></div>' + talentRows(r.o.talents); (r.o.genes || []).forEach(function (g) { d += '<div class="kv"><span>' + esc(g.name) + '</span><span>' + esc(g.text) + ' <span class="dim">(' + esc(g.genotype || '') + ')</span></span></div>'; }); }
    else if (r.kind === 'memorial') { d = '<h2>In memory</h2>'; (h.memorial || []).slice().reverse().forEach(function (m) { d += '<div class="kv"><span>' + esc(m.name) + ' <span class="dim">' + esc(m.type) + '</span></span><span>Day ' + m.born + ' - ' + m.died + (m.produce ? ' · ' + m.produce + ' ' + esc(m.productName || 'goods') : '') + (m.cause === 'sold' ? ' · sold' : '') + '</span></div>'; }); }
    else if (r.kind === 'feed') d = '<h2>Feeding trough</h2><div class="sub">' + r.st.troughHave + ' / ' + r.st.troughCap + ' · ' + (Math.round(r.st.perDay * 10) / 10) + ' eaten per day</div><div class="facts">The animals eat from this trough every day (lowest stars first). Better feed gives better produce and happier animals. An empty trough means hungry animals: they give much less and get grumpy - but nobody starves.</div>';
    else if (r.kind === 'treat') d = '<h2>Treats</h2><div class="facts">One treat a day per stable makes everyone happier (mood +8). Special feeds from the food dungeons (✦) have extra effects for a few days - Sunbloom Nectar is needed for a legendary birth.</div>' + (r.st.buffs || []).map(function (b) { return '<div class="kv"><span>' + esc(b.name) + '</span><span>' + hours(b.hours) + ' · ' + esc(b.text || '') + '</span></div>'; }).join('');
    else if (r.kind === 'order') d = '<h2>Order board</h2><div class="facts">Order animals with gold from your purse. They are delivered to this stable the next morning. Females give the daily produce, males are needed for breeding and fatten faster. Every animal has a grade, some bring a talent - breed the best ones to get finer offspring, stronger talents and rare lines.</div>';
    else if (r.kind === 'collect') d = '<h2>' + collectLabel(r.st) + '</h2><div class="facts">Every animal puts its daily produce into the basket (up to a week). Happy, well-fed animals of a high grade give more and better produce.</div>';
    else d = '<div class="sub">' + esc(r.text || '') + '</div>';
    var acts = animalActions(r);
    A.act = clamp(A.act, 0, Math.max(0, acts.length - 1));
    if (A.col === 1 && acts[A.act] && acts[A.act].id === 'breed') d = pairDetail(r.a, r.a.partners.filter(function (p) { return p.uid === acts[A.act].partner; })[0]);
    html += '<div class="col' + (A.col === 1 ? '' : ' inactive') + '" style="flex:0 0 36vw"><div class="detail scroll" style="flex:1">' + d + '</div><div class="list" style="flex:0 0 auto;max-height:40vh;overflow:auto">';
    acts.forEach(function (x, i) { html += '<div class="act' + (A.col === 1 && i === A.act ? ' sel' : '') + (x.dis ? ' dis' : '') + '" data-aact="' + i + '"><span class="grow">' + esc(x.label) + '</span><span class="meta">' + esc(x.meta || '') + '</span></div>'; });
    html += '</div></div>';
    $('main').innerHTML = html;
    on('[data-arow]', 'click', function () { A.row = +this.getAttribute('data-arow'); A.col = 0; render(); });
    on('[data-aact]', 'click', function () { A.col = 1; A.act = +this.getAttribute('data-aact'); animalAction(); });
    var el = document.querySelector('#animalList .row.sel'); if (el) el.scrollIntoView({ block: 'nearest' });
  }
  function animalAction() {
    var r = animalRows()[S.animals.row], x = animalActions(r)[S.animals.act];
    if (!x) return;
    if (x.dis) { sound('error'); toast(x.why || x.meta || 'Not possible right now.'); return; }
    var a = r && r.a;
    if (x.id === 'collect') send('collect', { housing: S.housing }, true);
    else if (x.id === 'fill') send('fillTrough', { housing: S.housing, mode: x.mode }, true);
    else if (x.id === 'treat') send('treat', { housing: S.housing, item: x.item }, true);
    else if (x.id === 'order') send('order', { type: x.type, sex: x.sex }, false);
    else if (x.id === 'droverbuy') send('droverBuy', { offer: r.o.index }, true);
    else if (x.id === 'breed') send('breed', { uid: a.uid, partner: x.partner }, true);
    else if (x.id === 'rename') { send('rename', { uid: a.uid, name: x.name }, false); S.nameIdx[a.uid] = 0; }
    else if (x.id === 'nextname') { S.nameIdx[a.uid] = (S.nameIdx[a.uid] || 0) + 1; sound('select'); render(); }
    else if (x.id === 'ration') send('ration', { uid: a.uid, on: !a.ration }, false);
    else if (x.id === 'sell') { S.confirm = { text: 'Sell ' + a.name + ' to Brannoc for ' + a.sellGold + ' gold? He says they\'ll retire on a farm near Falkreath.', op: 'sellAnimal', data: { uid: a.uid } }; S.overlay = 'confirm'; sound('select'); render(); }
    else if (x.id === 'cureAnimal') send('cureAnimal', { uid: a.uid }, true);
    else if (x.id === 'slaughter') {
      var produce = a.produce && a.productName ? ' ' + (a.sex === 'm' ? 'He' : 'She') + ' gave you ' + a.produce + ' ' + a.productName + '.' : '';
      var second = { text: a.name + ' looks at you with big trusting eyes. Really?', op: 'slaughter', data: { uid: a.uid }, yes: 'Yes. Really.', no: a.sex === 'm' ? 'He stays' : 'She stays' };
      S.confirm = { text: 'Are you sure you want to send ' + (a.displayName || a.name) + ' to the butcher?' + produce + ' (≈' + a.meatNow + ' ' + a.meatName + ' ' + STAR + a.meatStar + ')', op: 'slaughter', data: { uid: a.uid },
        yes: 'Send ' + (a.sex === 'm' ? 'him' : 'her'), no: 'Not today', next: a.confirmTwice ? second : null };
      S.overlay = 'confirm'; sound('select'); render();
    }
  }

  // ---- fish pond
  function pondRows() {
    var P = (S.st.husbandry || {}).pond || {}, rows = [];
    if (!P.built) return rows;
    if ((P.fish || []).some(function (f) { return f.ready; })) rows.push({ kind: 'harvestAll' });
    (P.fish || []).forEach(function (f) { rows.push({ kind: 'fish', f: f }); });
    (P.shop || []).forEach(function (sh) { rows.push({ kind: 'buy', s: sh }); if (sh.caught > 0) rows.push({ kind: 'stock', s: sh }); });
    return rows;
  }
  function renderPond() {
    var P = (S.st.husbandry || {}).pond || {}, rows = pondRows(), R = S.pond;
    R.row = clamp(R.row, 0, Math.max(0, rows.length - 1));
    var h = '<div class="col" style="flex:1 1 52vw"><div class="colhead">Fish pond · ' + (P.built ? (P.count || 0) + ' / ' + (P.capacity || 0) + ' fish · ' + esc((P.feed || {}).name || 'Fish Feed') + ': ' + ((P.feed || {}).have || 0) + (P.frozen ? ' · <span class="lock">frozen - no growth</span>' : '') : 'not built') + '</div><div class="list" id="pondList">';
    if (!P.built) h += '<div class="row off"><span class="grow">Build the ' + esc(P.upgradeName || 'Fish Pond') + ' (Architect\'s Table).</span></div>';
    rows.forEach(function (r, i) {
      var sel = i === R.row, name, meta = '';
      if (r.kind === 'harvestAll') { name = '<b>Harvest all grown fish</b>'; }
      else if (r.kind === 'fish') { name = esc(r.f.name) + (r.f.hungryDays ? '<span class="badge dry">hungry ' + r.f.hungryDays + ' d</span>' : ''); meta = '<span class="prog' + (r.f.ready ? ' ripe' : '') + '"><span class="fill" style="width:' + r.f.growth + '%"></span></span> ' + pips(r.f.star); }
      else if (r.kind === 'buy') { name = '<span class="dim">Buy young</span> ' + esc(r.s.name); meta = r.s.price + ' gold'; }
      else { name = '<span class="dim">Release a caught</span> ' + esc(r.s.name); meta = r.s.caught + ' in the pantry'; }
      h += '<div class="row' + (sel ? ' sel' : '') + '" data-prow2="' + i + '"><span class="grow">' + name + '</span><span class="meta">' + meta + '</span></div>';
    });
    h += '</div></div><div class="col" style="flex:0 0 30vw"><div class="detail"><h2>Fish farming</h2><div class="facts">Young fish eat Fish Feed every day and grow until they can be harvested. Better feed gives better fish. ' + ((S.st.season || {}).active ? 'In winter the pond freezes and the fish rest.' : '') + ' You can also release fish caught in the forest - they start half grown.</div></div>';
    h += '<div id="cookbtn" class="sel' + (rows.length ? '' : ' dis') + '" data-pgo="1">' + (rows[R.row] && rows[R.row].kind !== 'fish' ? 'OK' : 'HARVEST') + '</div></div>';
    $('main').innerHTML = h;
    on('[data-prow2]', 'click', function () { R.row = +this.getAttribute('data-prow2'); render(); });
    on('[data-pgo]', 'click', function () { pondAction(); });
  }
  function pondAction() {
    var r = pondRows()[S.pond.row];
    if (!r) { sound('error'); return; }
    if (r.kind === 'harvestAll') send('harvestFish', { uid: '' }, true);
    else if (r.kind === 'fish') { if (!r.f.ready) { sound('error'); toast(r.f.name + ' is still growing (' + r.f.growth + '%).'); return; } send('harvestFish', { uid: r.f.uid }, true); }
    else if (r.kind === 'buy') send('buyFry', { species: r.s.id }, true);
    else send('stockFish', { species: r.s.id }, true);
  }

  // ---- smelter / stonemason / tool bench (forest plan phase A/B): queue orders (tool bench: the tool goes into the inventory), they work in game time, results go straight to the store
  function procRows() {
    var P = S.st.station || {}, rows = [], K = benchCraft();
    if (K && S.bench === 'custom') return [{ kind: 'cpick', k: 'kind', name: 'Tool' }, { kind: 'cpick', k: 'ore', name: 'Head' }, { kind: 'cpick', k: 'wood', name: 'Handle' }, { kind: 'cgo' }];
    if (K && S.bench === 'refine') return K.mats.map(function (m) { return { kind: 'refine', m: m }; });
    (P.recipes || []).forEach(function (r) { if (!K || (r.kind === 'bow') === (S.bench === 'bows')) rows.push({ kind: 'recipe', r: r }); });
    (P.orders || []).forEach(function (o) { rows.push({ kind: 'order', o: o }); });
    if (P.next) rows.push({ kind: 'upgrade', u: P.next });
    return rows;
  }
  function procMax(r) { var P = S.st.station || {}; return Math.max(1, Math.min(P.maxQty || 99, r.afford || 0)); }
  // ---- 12.12.2026: tool bench pages "Custom Tool" (any ore + any wood at top hardness) and "Refinement" (10 stages per material)
  function benchCraft() { return S.panel === 'station' && S.st && S.st.station && S.st.station.craft || null; }
  function benchTab(id) { if (S.bench === id) return; S.bench = id; S.proc.row = 0; S.proc.qty = 1; sound('tab'); render(); }
  function benchCycle(d) { var i = 0; BENCH_TABS.forEach(function (t, k) { if (t.id === S.bench) i = k; }); benchTab(BENCH_TABS[(i + d + BENCH_TABS.length) % BENCH_TABS.length].id); }
  function benchMats(ore) { return benchCraft().mats.filter(function (m) { return m.ore === ore; }); }
  function toolLine(m) { return m.now[0].replace(/^Tools: /, ''); }
  function customPick() {
    var c = S.cust, o = benchMats(true), w = benchMats(false); c.ore = (c.ore + o.length) % o.length; c.wood = (c.wood + w.length) % w.length; c.kind = (c.kind + 2) % 2;
    return { kind: c.kind ? 'axe' : 'pickaxe', ore: o[c.ore], wood: w[c.wood] };
  }
  function customCost() {
    var C = benchCraft().custom, x = customPick(), sh = x.ore.item === 'ingot_shadowsteel', m = [{ name: x.ore.name + ' Ingot', qty: C.ingots + (sh ? C.shadowsteel : 0), have: x.ore.have }, { name: x.wood.name, qty: C.logs, have: x.wood.have }];
    if (!sh) m.push({ name: C.shadowName, qty: C.shadowsteel, have: C.shadowHave });
    var miss = m.some(function (q) { return q.have < q.qty; }) || C.repHave < C.reputation;
    return { materials: m, gold: 0, reputation: C.reputation, missing: miss };
  }
  function stageBar(m) { var s = ''; for (var i = 1; i <= benchCraft().maxStage; i++) s += '<span class="stg' + (i <= m.stage ? ' on' : '') + '"></span>'; return '<span class="stgs">' + s + '</span>'; }
  function jobHtml(j, what) { return j ? '<div class="detail job"><b>' + esc(j.name) + '</b> <span class="prog"><span class="fill" style="width:' + Math.round(j.progress * 100) + '%"></span></span> ' + what + ' in ' + hours(j.etaHours) + '</div>' : ''; }
  function renderCraft(K) {
    var rows = procRows(), R = S.proc, custom = S.bench === 'custom', h = '<div class="col" style="flex:1 1 46vw"><div class="colhead">', btn, dis;
    R.row = clamp(R.row, 0, rows.length - 1);
    var cur = rows[R.row];
    h += K.locked ? '<span class="lock">' + esc(K.locked) + '</span>' : custom ? 'Any head with any handle, as hard as the strongest tool' : 'Every stage makes a material a little better - in every tool and bow made of it';
    h += '</div><div class="list" id="procList">';
    if (custom) {
      var x = customPick(), val = { kind: x.kind === 'axe' ? "Forester's Axe" : 'Pickaxe', ore: x.ore.short, wood: x.wood.short }, fx = { kind: '', ore: toolLine(x.ore), wood: toolLine(x.wood) };
      rows.forEach(function (r, i) {
        var sel = i === R.row;
        h += r.kind === 'cpick' ? '<div class="row' + (sel ? ' sel' : '') + '" data-crow="' + i + '"><span class="grow">' + r.name + (fx[r.k] ? ' <span class="dim">' + esc(fx[r.k]) + '</span>' : '') + '</span><span class="meta">◀ <b>' + esc(val[r.k]) + '</b> ▶</span></div>'
          : '<div class="row' + (sel ? ' sel' : '') + '" data-crow="' + i + '"><span class="grow">Forge this tool</span></div>';
      });
      var cc = customCost();
      h += '</div></div><div class="col" style="flex:0 0 28vw">' + jobHtml(K.forge, 'ready') + '<div class="detail scroll" style="flex:1"><h2>' + esc(x.ore.short + ' & ' + x.wood.short + ' ' + val.kind) + '</h2><div class="sub ok">' + esc(fx.ore) + '</div><div class="sub ok">' + esc(fx.wood) + '</div><hr><div class="sub">Hardness of a tier 8 tool. Ready in ' + hours(K.custom.hours) + '. It goes into your inventory and gets a place of honour in the shed.</div><hr>' + costHtml(cc) + '</div>';
      btn = 'FORGE'; dis = !!(K.locked || K.forge || cc.missing);
    } else {
      var last = null;
      rows.forEach(function (r, i) {
        var m = r.m;
        if (m.ore !== last) { h += '<div class="grp">' + (m.ore ? 'Ingots' : 'Woods') + '</div>'; last = m.ore; }
        h += '<div class="row ind' + (i === R.row ? ' sel' : '') + '" data-crow="' + i + '"><span class="grow">' + esc(m.name) + ' <span class="dim">' + esc(toolLine(m)) + '</span></span><span class="meta">' + stageBar(m) + ' <b>' + m.stage + '</b>/' + K.maxStage + '</span></div>';
      });
      var y = cur.m;
      h += '</div></div><div class="col" style="flex:0 0 28vw">' + jobHtml(K.job, 'ready') + '<div class="detail scroll" style="flex:1"><h2>' + esc(y.name) + '</h2>' + y.now.map(function (t) { return '<div class="sub">' + esc(t) + '</div>'; }).join('');
      if (y.cost) {
        h += '<hr><div class="sub"><b>Stage ' + (y.stage + 1) + '</b></div>' + y.next.map(function (t) { return '<div class="sub ok">' + esc(t) + '</div>'; }).join('') +
          '<hr><div class="kv"><span>Chance of success</span><span class="' + (y.risk > 0.3 ? 'bad' : 'ok') + '">' + pct(1 - y.risk) + '</span></div><div class="kv"><span>Time</span><span>' + hours(y.hours) + '</span></div>' + costHtml(y.cost) +
          '<div class="sub">If it fails, the material' + (K.waste ? ' is half lost' : ' is lost') + ', but ' + (y.stage ? 'stage ' + y.stage + ' stays' : 'nothing gets worse') + '.</div>';
      } else h += '<hr><div class="sub ok">Refined to the limit.</div>';
      btn = 'REFINE'; dis = !!(K.locked || K.job || !y.cost || y.cost.missing);
    }
    h += '<div id="cookbtn" class="sel' + (dis ? ' dis' : '') + '" data-qgo="1">' + btn + '</div></div>';
    $('main').innerHTML = h;
    on('[data-crow]', 'click', function () { var i = +this.getAttribute('data-crow'); if (R.row === i) procAccept(); else { R.row = i; sound('select'); render(); } });
    on('[data-qgo]', 'click', function () { if (custom) R.row = 3; procAccept(); });
    var sel = document.querySelector('#procList .sel'); if (sel) sel.scrollIntoView({ block: 'nearest' });
  }
  function craftAccept(x) {
    var K = benchCraft();
    if (x.kind === 'cpick') { procAdjust(1); return; }
    if (K.locked) { sound('error'); toast(K.locked); return; }
    if (x.kind === 'cgo') {
      var c = customCost(), t = customPick();
      if (K.forge || c.missing) { sound('error'); toast(K.forge ? 'A custom tool is being forged already.' : 'Not enough material.'); return; }
      S.confirm = { text: 'Forge this tool? ' + t.ore.short + ' head, ' + t.wood.short + ' handle.', op: 'forge', data: { kind: t.kind, ore: t.ore.id, wood: t.wood.id } };
    } else {
      var m = x.m, why = !m.cost ? 'Refined to the limit.' : K.job ? 'Something is being refined already - one material at a time.' : m.cost.missing;
      if (why) { sound('error'); toast(why); return; }
      S.confirm = { text: 'Refine ' + m.name + ' to stage ' + (m.stage + 1) + '? ' + hours(m.hours) + ', ' + pct(1 - m.risk) + ' chance of success.', op: 'refine', data: { mat: m.id } };
    }
    S.overlay = 'confirm'; sound('select'); render();
  }
  function renderStation() {
    if (benchCraft() && (S.bench === 'custom' || S.bench === 'refine')) { renderCraft(benchCraft()); return; }
    var P = S.st.station || {}, rows = procRows(), R = S.proc;
    R.row = clamp(R.row, 0, Math.max(0, rows.length - 1));
    var cur = rows[R.row];
    if (cur && cur.kind === 'recipe') R.qty = clamp(R.qty, 1, procMax(cur.r));
    var fuel = (P.fuel || []).map(function (f) { return esc(f.name) + ': ' + f.have; }).join(' · ');
    var h = '<div class="col" style="flex:1 1 46vw"><div class="colhead">' + (P.built ? 'Active slots ' + P.slots + ' · ' + (P.batch || 1) + ' at once · queue ' + (P.orders || []).length + ' / ' + P.queueMax + ' · speed ' + Math.round((P.speed || 1) * 100) + '%' + (fuel ? ' · ' + fuel : '') : '<span class="lock">not built yet - use its build site</span>') + '</div><div class="list" id="procList">';
    var lastKind = '';
    rows.forEach(function (x, i) {
      var sel = i === R.row, name = '', meta = '';
      if (x.kind !== lastKind) { h += '<div class="grp">' + (x.kind === 'recipe' ? 'Orders' : x.kind === 'order' ? 'Queue' : 'Upgrade') + '</div>'; lastKind = x.kind; }
      if (x.kind === 'recipe') {
        var r = x.r, q = sel ? R.qty : 1;
        name = esc(r.name) + ' <span class="dim">' + r.inputs.map(function (n) { return n.qty + ' ' + esc(n.name); }).join(' + ') + (r.fuel ? ' + ' + r.fuel + ' firewood' : '') + '</span>';
        meta = (sel ? '◀ <b>' + q + '</b> ▶ · ' : '') + 'can make ' + r.afford + (r.toPlayer ? ' · tier ' + r.tier + (r.ownedTier >= r.tier ? ' · <span class="ok">owned</span>' : '') : r.crockery ? ' · clean ' + r.stock + ' in the kitchen' : ' · in store ' + r.stock + '/' + r.capacity);
        h += '<div class="row ind' + (sel ? ' sel' : '') + (r.afford < 1 ? ' off' : '') + '" data-qrow="' + i + '"><span class="grow">' + name + '</span><span class="meta">' + meta + '</span></div>';
      } else if (x.kind === 'order') {
        var o = x.o;
        name = esc(o.name) + ' <span class="dim">' + o.made + ' / ' + o.qty + '</span>' + (o.tray ? '<span class="badge dry">tray full: ' + o.tray + ' waiting</span>' : '');
        meta = o.active ? '<span class="prog"><span class="fill" style="width:' + Math.round(o.progress * 100) + '%"></span></span> ' + hours(o.etaHours) : 'waiting';
        h += '<div class="row ind' + (sel ? ' sel' : '') + '" data-qrow="' + i + '"><span class="grow">' + name + '</span><span class="meta">' + meta + '</span></div>';
      } else {
        h += '<div class="row ind' + (sel ? ' sel' : '') + (x.u.reason ? ' off' : '') + '" data-qrow="' + i + '"><span class="grow">' + esc(x.u.name) + '</span><span class="meta">' + x.u.slots + ' slot(s) · ' + (x.u.batch || 1) + ' at once · queue ' + x.u.queueMax + ' · ' + Math.round(x.u.speed * 100) + '%</span></div>';
      }
    });
    if (!rows.length) h += '<div class="row off"><span class="grow">Nothing to do here.</span></div>';
    h += '</div></div><div class="col" style="flex:0 0 28vw"><div class="detail scroll" style="flex:1">';
    var btn = 'OK', dis = true;
    if (cur && cur.kind === 'recipe') {
      var r2 = cur.r, q2 = R.qty;
      var bt = Math.max(1, P.batch || 1), cyc = Math.ceil(q2 / bt);
      if (r2.toPlayer) h += '<h2>' + esc(r2.name) + '</h2><div class="sub">' + (r2.kind === 'bow' ? 'Bow' : 'Tool tier ' + r2.tier) + ' - ready in ' + hours(r2.hours) + '. The material is taken now; the finished ' + (r2.kind === 'bow' ? 'bow' : 'tool') + ' goes into your inventory.' + (r2.ownedTier >= 0 && r2.kind !== 'bow' ? ' Your best ' + (r2.kind === 'axe' ? 'axe' : 'pickaxe') + ': tier ' + r2.ownedTier + '.' : '') + '</div>' + (r2.effects || []).map(function (t) { return '<div class="sub ok">' + esc(t) + '</div>'; }).join('') + (r2.kind === 'bow' ? '<div class="sub">Works in Willa\'s forests, on the animals there.</div>' : '') + '<hr>';
      else h += '<h2>' + esc(r2.name) + ' ×' + q2 + '</h2><div class="sub">' + hours(r2.hours * cyc) + ' in total - ' + Math.min(bt, q2) + ' at once, ' + cyc + ' run(s) of ' + (Math.round(r2.hours * 100) / 100) + ' h. The material is taken now; finished units go straight into the store.</div><hr>';
      r2.inputs.forEach(function (n) { h += '<div class="kv"><span>' + esc(n.name) + '</span><span class="' + (n.have >= n.qty * q2 ? 'ok' : 'bad') + '">' + n.have + ' / ' + n.qty * q2 + '</span></div>'; });
      if (r2.fuel) { var fh = 0; (P.fuel || []).forEach(function (f) { fh += f.have; }); h += '<div class="kv"><span>Firewood</span><span class="' + (fh >= r2.fuel * q2 ? 'ok' : 'bad') + '">' + fh + ' / ' + r2.fuel * q2 + '</span></div>'; }
      if (!r2.toPlayer && !r2.crockery) h += '<div class="kv"><span>Store after</span><span>' + Math.min(r2.capacity, r2.stock + q2 * r2.qty) + ' / ' + r2.capacity + '</span></div>';
      btn = r2.toPlayer ? 'FORGE' : 'ADD ' + q2; dis = !P.built || r2.afford < 1 || (P.orders || []).length >= P.queueMax;
    } else if (cur && cur.kind === 'order') {
      var o2 = cur.o;
      h += '<h2>' + esc(o2.name) + '</h2><div class="sub">' + o2.made + ' of ' + o2.qty + ' made' + (o2.active ? ', ready in ' + hours(o2.etaHours) : ', waiting for a free slot') + '.</div>' + (o2.tray ? '<div class="sub bad">The store is full - ' + o2.tray + ' finished unit(s) wait in the output tray, this slot pauses.</div>' : '') + '<hr><div class="sub">Cancel returns the material of every unit that is not finished yet.</div>';
      btn = 'CANCEL'; dis = false;
    } else if (cur && cur.kind === 'upgrade') {
      var u = cur.u;
      h += '<h2>' + esc(u.name) + '</h2><div class="sub">' + u.slots + ' active slot(s), ' + (u.batch || 1) + ' at once, queue ' + u.queueMax + ', speed ' + Math.round(u.speed * 100) + '%</div><hr>';
      h += costHtml({ materials: u.materials, gold: u.gold, reputation: u.reputation }) + (u.reason ? '<div class="sub bad">' + esc(u.reason) + '</div>' : '');
      btn = 'UPGRADE'; dis = !!u.reason;
    }
    h += '</div><div id="cookbtn" class="sel' + (dis ? ' dis' : '') + '" data-qgo="1">' + btn + '</div></div>';
    $('main').innerHTML = h;
    on('[data-qrow]', 'click', function () { var i = +this.getAttribute('data-qrow'); if (S.proc.row === i) procAccept(); else { S.proc.row = i; S.proc.qty = 1; sound('select'); render(); } });
    on('[data-qgo]', 'click', function () { procAccept(); });
    var sel = document.querySelector('#procList .sel'); if (sel) sel.scrollIntoView({ block: 'nearest' });
  }
  function procAccept() {
    var P = S.st.station || {}, x = procRows()[S.proc.row];
    if (!x) { sound('error'); return; }
    if (x.kind === 'cpick' || x.kind === 'cgo' || x.kind === 'refine') { craftAccept(x); return; }
    if (x.kind === 'recipe') {
      if (!P.built) { sound('error'); toast('Build it first (build site next to it).'); return; }
      if (x.r.afford < 1) { sound('error'); toast('Not enough material.'); return; }
      send('procAdd', { station: P.id, recipe: x.r.id, qty: S.proc.qty }, false);
    } else if (x.kind === 'order') {
      S.confirm = { text: 'Cancel ' + x.o.name + ' (' + x.o.made + ' / ' + x.o.qty + ')? The material of the unfinished units goes back into the store.', op: 'procCancel', data: { station: P.id, uid: x.o.uid } };
      S.overlay = 'confirm'; sound('select'); render();
    } else {
      if (x.u.reason) { sound('error'); toast(x.u.reason); return; }
      send('procUpgrade', { station: P.id }, true);
    }
  }
  function procAdjust(d) {
    var x = procRows()[S.proc.row];
    if (x && x.kind === 'cpick') { S.cust[x.k] += d; customPick(); sound('select'); render(); return; }
    if (!x || x.kind !== 'recipe') return;
    var m = procMax(x.r), q = S.proc.qty + d;
    S.proc.qty = q < 1 ? m : (q > m ? 1 : q); sound('select'); render();
  }

  // 12.12.2026 (user): the architect's table is the one place where everything is built (no signposts any more); only beds are built on the spot.
  // The plans are sorted into tabs (areas of the garden) and, inside a tab, into groups. Rule = [start of the upgrade id, tab, group].
  var BUILD_RULES = [['garden_', 'b_beds', 'More beds'], ['field_', 'b_beds', 'South garden'], ['raised_beds_', 'b_beds', 'Better soil'], ['lanterns_', 'b_garden', 'Lanterns'], ['scarecrow', 'b_beds', 'Protection'],
    ['station_mill', 'b_garden', 'Garden square'], ['seed_table', 'b_garden', 'Garden square'], ['compost_heap', 'b_garden', 'Garden square'], ['irrigation_', 'b_garden', 'Water'], ['fish_pond', 'b_garden', 'Pond'],
    ['terrace_', 'b_yard', 'Stone terrace'], ['smelter_', 'b_yard', 'Smelter'], ['stonemason_', 'b_yard', 'Stonemason'], ['toolbench_', 'b_yard', 'Tool bench'],
    ['woodshed_', 'b_store', 'Wood'], ['stone_yard_', 'b_store', 'Stone'], ['ore_store_', 'b_store', 'Ore and ingots'],
    ['coop_', 'b_animals', 'Chickens'], ['pasture_coop', 'b_animals', 'Chickens'], ['barn_', 'b_animals', 'Cows'], ['goat_pen', 'b_animals', 'Goats'], ['pasture_cattle', 'b_animals', 'Pasture for cows and goats'],
    ['pigsty_', 'b_animals', 'Pigs'], ['pasture_pigs', 'b_animals', 'Pigs'], ['apiary_', 'b_animals', 'Bees'], ['hutch_', 'b_animals', 'Rabbits'], ['', 'b_animals', 'All animals']];
  function buildRule(u) { for (var i = 0; i < BUILD_RULES.length; i++) if (u.id.indexOf(BUILD_RULES[i][0]) === 0) return i; return BUILD_RULES.length - 1; }
  function isBuildTab(id) { return (id || S.tab).indexOf('b_') === 0; }
  function buildReady(tab) { return (S.st.upgrades || []).filter(function (u) { return !u.owned && !u.reason && BUILD_RULES[buildRule(u)][1] === tab; }).length; }
  function buildRows() {
    var rows = (S.st.upgrades || []).map(function (u, i) { var r = buildRule(u); return { u: u, i: i, r: r }; }).filter(function (x) { return BUILD_RULES[x.r][1] === S.tab; });
    rows.sort(function (a, b) { return a.r - b.r || a.i - b.i; });
    rows = rows.map(function (x) { x.u.group = BUILD_RULES[x.r][2]; return x.u; });
    // the built terrace: its stone can be changed here
    if (S.tab === 'b_yard') rows.forEach(function (u, i) { if (u.id === 'terrace_1' && u.owned) rows[i] = { id: '@terrace', name: 'Stone Terrace: change the stone', group: u.group, stone: true }; });
    return rows;
  }
  function renderBuild() {
    var rows = buildRows(), nNow = buildReady(S.tab), group = '';
    var freeBeds = (S.st.plots || []).filter(function (p) { return !p.locked && !p.built && p.buildingHours == null; }).length;
    var h = '<div class="col" style="flex:1 1 50vw"><div class="colhead">Building plans · ' + nNow + ' ready to build' + (S.tab === 'b_beds' ? ' · ' + freeBeds + ' empty bed site' + (freeBeds === 1 ? '' : 's') : '') + ' · reputation ' + Math.floor(S.st.reputation || 0) + '</div><div class="list" id="buildList">';
    S.build.row = clamp(S.build.row, 0, Math.max(0, rows.length - 1));
    rows.forEach(function (u, i) {
      if (u.group !== group) { group = u.group; h += '<div class="grp">' + esc(group) + '</div>'; }
      var st = u.stone ? '' : u.owned ? '<span class="ok">✓ built</span>' : (u.reason ? '<span class="lock">🔒</span>' : '<span class="ok">available</span>');
      h += '<div class="row' + (i === S.build.row ? ' sel' : '') + (u.owned ? ' off' : '') + '" data-brow="' + i + '"><span class="grow">' + esc(u.name) + '</span><span class="meta">' + st + '</span></div>';
    });
    h += '</div></div>';
    var u = rows[S.build.row];
    h += '<div class="col" style="flex:0 0 33vw"><div class="detail scroll" style="flex:1">';
    if (u) {
      h += '<h2>' + esc(u.name) + '</h2><div class="sub">' + (u.stone ? 'Every kind of stone gives the work yard a different bonus.' : esc(u.effects)) + '</div><hr>';
      if (!u.stone) h += u.owned ? '<div class="sub ok">Built.</div>' : costHtml({ materials: u.materials, gold: u.gold, reputation: u.reputation }) + (u.reason ? '<div class="sub bad">' + esc(u.reason) + '</div>' : '');
      h += '<div class="facts">Everything you build here appears at its place in the garden. Garden beds are the exception: build them right at the empty bed site.</div>';
    }
    h += '</div><div id="cookbtn" class="sel' + (u && (u.stone || !u.owned && !u.reason) ? '' : ' dis') + '" data-bbuy="1">' + (u && u.stone ? 'CHOOSE STONE' : 'BUILD') + '</div></div>';
    $('main').innerHTML = h;
    on('[data-brow]', 'click', function () { S.build.row = +this.getAttribute('data-brow'); render(); });
    on('[data-bbuy]', 'click', function () { buyUpgrade(); });
    var el = document.querySelector('#buildList .row.sel'); if (el) el.scrollIntoView({ block: 'nearest' });
  }
  function openTerrace() {
    S.terrace = { row: 0, sure: '' }; terraceStones().forEach(function (t, i) { if (t.current) S.terrace.row = i; });
    S.panel = 'terrace'; S.terraceFromTable = true; sound('select'); render();
  }
  function buyUpgrade() {
    var u = buildRows()[S.build.row];
    if (u && u.stone) { openTerrace(); return; }
    if (!u || u.owned) { sound('error'); return; }
    if (u.reason) { sound('error'); toast(u.reason); return; }
    send('upgrade', { upgrade: u.id }, true);
  }

  // ---- plant overlay: only seeds the player has, grouped by kind (collapsible), star columns, then amount / fertiliser / PLANT
  function plantCrops() {
    return (S.st.crops || []).filter(function (c) { return (c.plot === S.plant.area || (BEDLIKE[c.plot] && BEDLIKE[S.plant.area])) && c.plantable !== false && total(c.seeds) + (c.legendary || 0) > 0; });
  }
  function plantGroups() {
    var groups = {}, order = [];
    plantCrops().forEach(function (c) { var k = c.category || 'other'; if (!groups[k]) { groups[k] = []; order.push(k); } groups[k].push(c); });
    order.sort(function (a, b) { return catName(a) < catName(b) ? -1 : 1; });
    return order.map(function (k) {
      var list = groups[k].sort(function (a, b) { return (a.locked - b.locked) || ((a.inSeason === false) - (b.inSeason === false)) || (a.name < b.name ? -1 : 1); }), n = 0;
      list.forEach(function (c) { n += total(c.seeds) + (c.legendary || 0); });
      return { cat: k, list: list, seeds: n };
    });
  }
  function plantRows() {
    var P = S.plant, gs = plantGroups(), rows = [], single = gs.length === 1;
    gs.forEach(function (g) {
      var open = single || !!P.open[g.cat];
      if (!single) rows.push({ kind: 'grp', g: g, open: open });
      if (open) g.list.forEach(function (c) { rows.push({ kind: 'crop', c: c, ind: !single }); });
    });
    if (P.slot == null) rows.push({ kind: 'plants' });
    rows.push({ kind: 'fert' }, { kind: 'go' });
    return rows;
  }
  function rowIndex(kind) { var r = plantRows(); for (var i = 0; i < r.length; i++) if (r[i].kind === kind) return i; return 0; }
  // 11.12. (user): the list says WHY a seed is locked - season or garden level
  function seasonList(c) { return (c.seasons || []).map(function (x) { return x.charAt(0).toUpperCase() + x.slice(1); }).join(' / '); }
  function cropBlock(c) {
    if (c.locked) return 'Garden level ' + c.minLevel + ' needed (you are ' + ((S.st.player || {}).level || 1) + ').';
    if (c.inSeason === false) return 'Not in season - plant in ' + seasonList(c) + '.';
    return '';
  }
  function cropBlockShort(c) { return c.locked ? 'Garden lv ' + c.minLevel : c.inSeason === false ? seasonList(c) + ' only' : ''; }

  function plantInfo(rc) {
    var P = S.plant, a = area(P.area), c = rc || crop(P.crop), h = '';
    if (!c) return '<div class="sub">Choose seeds on the left: ◀ ▶ picks the star, A takes them.</div>';
    var star = rc ? P.star : P.chosenStar, have = seedsOf(c, star), f = P.fert ? fert(P.fert) : null, plants = rc ? Math.min(a.capacity, Math.max(1, have)) : P.plants;
    if (P.slot != null) plants = slotSeeds(c);
    h += '<h2>' + ico('ingredients', c.produce, 'big') + esc(c.name) + ' ' + starLbl(star) + '</h2>';
    var block = cropBlock(c);
    if (block) h += '<div class="sub bad">' + esc(block) + '</div>';
    h += '<div class="kv"><span>Seeds</span><span class="' + (have >= plants ? 'ok' : 'bad') + '">' + have + ' ' + starLbl(star) + (rc ? '' : ' · needs ' + plants) + '</span></div>';
    if (P.slot != null) h += '<div class="sub dim">Each patch takes ' + (c.slotPlants || 2) + ' seed' + ((c.slotPlants || 2) === 1 ? '' : 's') + ' (' + (c.slotPlants || 2) + ' plant' + ((c.slotPlants || 2) === 1 ? '' : 's') + ').</div>';
    h += '<div class="kv"><span>Ripe in</span><span>about ' + hours(c.growHours) + ' when kept moist</span></div>';
    if (P.slot != null) h += '<div class="kv"><span>Space</span><span>' + cropSlotsText(c) + ', ' + (c.slotPlants || 2) + ' plant' + ((c.slotPlants || 2) === 1 ? '' : 's') + (c.slots >= 4 ? ' (small tree, limited harvests)' : '') + '</span></div>';
    h += '<div class="kv"><span>Yield</span><span>about ' + Math.round(c.yieldPerPlant * plants * (f ? f.yieldMult : 1) * (1 + S.st.tuning.waterYieldBonus)) + ' ' + esc(c.produceName) + '</span></div>';
    if (c.regrowHours > 0) h += '<div class="kv"><span>Regrows</span><span>every ' + hours(c.regrowHours) + (c.maxHarvests ? ' (' + c.maxHarvests + ' harvests)' : '') + '</span></div>';
    if (c.seasons && c.seasons.length && S.st.season && S.st.season.active) h += '<div class="kv"><span>Seasons</span><span>' + esc(c.seasons.join(', ')) + '</span></div>';
    if (c.hardy && S.st.season && S.st.season.active) h += '<div class="kv"><span>Frost</span><span>Frost-resistant (rests in winter)</span></div>';   // runde 4
    var mu = star >= 6 ? 99 : star + a.muOffset + (f ? f.qualityBonus : 0) + S.st.tuning.waterQualityBonus;
    if (star >= 6) h += '<div class="sub legend">Legendary seeds from the forest: every harvest is ' + STAR + '5, and a quarter more of it.</div>';
    h += '<div class="ihead" style="margin-top:1vh">Expected stars, well watered</div>' + distHtml(mu);
    if (rc && P.crop && P.crop !== c.id) { var cc = crop(P.crop); if (cc) h += '<div class="sub dim">Chosen: ' + esc(cc.name) + ' ' + starLbl(P.chosenStar) + '</div>'; }
    return h;
  }

  // seeds a slot planting needs: one planting (slot) or as many as fit into the free slots ("plant all")
  function slotPlantings(c) { var P = S.plant; if (P.slot >= 0) return 1; return Math.max(1, Math.floor((P.free || 0) / Math.max(1, Math.min(c.slots || 1, 2)))); }
  function slotSeeds(c) { return (c.slotPlants || 2) * slotPlantings(c); }
  function plantHtml() {
    var P = S.plant, a = area(P.area), rows = plantRows(), h = '<div class="box wide"><h3>Plant · ' + plotTitle({ area: P.area, index: P.index }) + (P.slot == null ? '' : P.slot < 0 ? ' · all free patches' : ' · patch ' + (P.slot + 1)) + '</h3><div class="pbody"><div class="pleft">';
    P.row = clamp(P.row, 0, rows.length - 1);
    var cur = rows[P.row];
    h += '<div class="gridg leg head"><span>Seeds you have</span>'; for (var s = 1; s <= 5; s++) h += '<span class="c">' + STAR + s + '</span>'; h += '<span class="c legend" title="Legendary">L</span><span class="t">ripe in</span></div>';
    rows.forEach(function (r, i) {
      var sel = i === P.row;
      if (r.kind === 'grp') { h += '<div class="grp' + (sel ? ' sel' : '') + '" data-prow="' + i + '"><span class="tw">' + (r.open ? '▾' : '▸') + '</span>' + esc(catName(r.g.cat)) + ' <span class="dim">(' + r.g.list.length + ' kind' + (r.g.list.length === 1 ? '' : 's') + ', ' + r.g.seeds + ' seeds)</span></div>'; return; }
      if (r.kind !== 'crop') return;
      var c = r.c, off = !!cropBlock(c);
      h += '<div class="gridg leg' + (r.ind ? ' ind' : '') + (sel ? ' sel' : '') + (off ? ' off' : '') + '" data-prow="' + i + '"><span>' + (P.crop === c.id ? '▸ ' : '') + ico('ingredients', c.produce) + esc(c.name) + (c.locked ? ' <span class="lock">🔒</span>' : '') + (c.inSeason === false ? ' <span class="lock">❄</span>' : '') + (c.multiHarvest ? ' <span class="dim">↻</span>' : '') + (P.slot != null && c.slots > 1 ? ' <span class="dim">▭' + c.slots + '</span>' : '') + '</span>';
      for (var k = 1; k <= 6; k++) h += '<span class="c' + (k === 6 ? ' legend' : '') + (seedsOf(c, k) ? '' : ' z') + (sel && P.star === k ? ' cur' : '') + (P.crop === c.id && P.chosenStar === k ? ' chosen' : '') + '" data-prow="' + i + '" data-pstar="' + k + '">' + (seedsOf(c, k) || '–') + '</span>';
      h += '<span class="t">' + (off ? '<span class="lock">' + esc(cropBlockShort(c)) + '</span>' : hours(c.growHours)) + '</span></div>';
    });
    var c = crop(P.crop), have = c ? seedsOf(c, P.chosenStar) : 0, f = P.fert ? fert(P.fert) : null;
    P.plants = clamp(P.plants, 1, a.capacity);
    var need = c && P.slot != null ? (c.slotPlants || 2) : P.plants;
    var ok = c && !cropBlock(c) && have >= need && (!f || f.have >= f.units);
    if (P.slot == null) h += '<div class="ctl' + (cur.kind === 'plants' ? ' sel' : '') + '" data-pk="plants"><span class="lbl">Plants</span><span class="arrow" data-pd="-1">◀</span><span class="qty">' + P.plants + '</span><span class="arrow" data-pd="1">▶</span><span class="dim">of ' + a.capacity + '</span></div>';
    else if (c) h += '<div class="ctl"><span class="lbl">Seeds</span><span class="qty">' + (P.slot < 0 ? Math.min(have - have % (c.slotPlants || 2), slotSeeds(c)) : (c.slotPlants || 2)) + '</span><span class="dim">' + (P.slot < 0 ? 'for the free patches' : 'for this patch') + '</span></div>';
    h += '<div class="ctl' + (cur.kind === 'fert' ? ' sel' : '') + '" data-pk="fert"><span class="lbl">Fertiliser</span><span>' + (f ? esc(f.name) + ' <span class="dim">(have ' + f.have + ')</span>' : 'none') + '</span></div>';
    h += '<div id="cookbtn" class="' + (cur.kind === 'go' ? 'sel' : '') + (ok ? '' : ' dis') + '" data-pk="go">PLANT</div>';
    h += '</div><div class="pright detail">' + plantInfo(cur.kind === 'crop' ? cur.c : null) + '</div></div><div class="foot">' +
      (S.device === 'gamepad' ? '<span><b>A</b> choose / plant</span><span><b>LS ◀▶</b> star / amount / group</span><span><b>B</b> cancel</span>' : '<span><b>Enter</b> choose / plant</span><span><b>← → / 1-5</b> star / amount</span><span><b>Ins</b> cancel</span>') + '</div></div>';
    return h;
  }

  function resultHtml() {
    var r = S.result, h = '<div class="box result"><h3>' + esc(r.title) + '</h3><div class="body">';
    var g = r.gained || {};
    for (var id in g) {
      var by = g[id].byStar || [], parts = [];
      for (var s = 5; s >= 1; s--) if (by[s - 1]) parts.push(STAR + s + ' ×' + by[s - 1]);
      h += '<div class="line"><span class="grow big">+' + total(by) + ' ' + esc(g[id].name) + '</span><span>' + parts.join(', ') + '</span></div>';
    }
    h += '<div class="detail"><hr>';
    (r.messages || []).forEach(function (m) { if (m.charAt(0) !== '+' || m.indexOf('XP') >= 0) h += '<div>' + esc(m) + '</div>'; });
    if (r.levelUp) h += '<div class="levelup">LEVEL UP! Gardening ' + r.levelUp + '</div>';
    h += '<div class="dim">' + Math.round(r.minutes || 0) + ' min passed</div></div></div><div class="foot">' + (S.device === 'gamepad' ? '<span><b>A</b> / <b>B</b> continue</span>' : '<span><b>Enter</b> continue</span>') + '<span class="hbtn" data-act-ok="1">OK</span></div></div>';
    return h;
  }

  function confirmHtml() {
    var c = S.confirm || {}, y = c.yes || 'Yes', n = c.no || 'No';
    return '<div class="box"><h3>Are you sure?</h3><div class="body"><div class="detail">' + esc(c.text) + '</div></div><div class="foot">' +
      (S.device === 'gamepad' ? '<span><b>A</b> ' + esc(y) + '</span><span><b>B</b> ' + esc(n) + '</span>' : '<span><b>Enter</b> ' + esc(y) + '</span><span><b>Ins</b> ' + esc(n) + '</span>') +
      '<span class="hbtn" data-cyes="1">' + esc(y) + '</span><span class="hbtn" data-cno="1">' + esc(n) + '</span></div></div>';
  }
  // 11.12.2026: a confirmation can ask a second time (sending a beloved / old / legendary animal to the butcher)
  function confirmYes() { var c = S.confirm; if (c && c.next) { S.confirm = c.next; sound('select'); render(); return; } S.overlay = null; S.confirm = null; if (c) send(c.op, c.data, true); }

  function helpHtml() {
    var g = S.device === 'gamepad', ov = S.panel === 'overview', rows = g ? [['D-pad ↑↓ / Left stick ↑↓', 'move'], ['Left stick ◀▶', 'open / close a group, change star or amount'],
      ['A', 'select / confirm'], ['B', 'back (closes on the top level)'], ['Right stick ↑↓', 'scroll the info'], ['View / Back', 'this help']]
      : [['Arrows / W A S D', 'move; left/right opens groups, changes star or amount'], ['Enter / Space', 'select / confirm'], ['Insert', 'back'], ['Esc', 'close'], ['1 - 5', 'seed star'], ['+ / -', 'amount'], ['H', 'this help']];
    if (ov) rows = rows.concat(g ? [['Right stick ◀▶', 'tabs'], ['X', 'harvest all ripe plots'], ['Left stick click', 'water every dry plot']] : [['Q / E', 'tabs'], ['F', 'harvest all ripe plots'], ['R', 'water every dry plot']]);
    var h = '<div class="box"><h3>' + esc($('title').textContent || 'Garden') + '</h3><div class="body"><div class="helpgrid">';
    rows.forEach(function (r) { h += '<b>' + esc(r[0]) + '</b><span>' + esc(r[1]) + '</span>'; });
    h += '</div><div class="facts">At a bed: tap it to pull weeds, to harvest when ripe, to water when dry (with water in the can) or to work in carried compost - the menu opens only when none of that applies. ' +
      'Every station has its own menu; the Architect\'s Table shows all beds and everything you can build. Keep the soil moist: dry soil grows slower and gives fewer and worse crops.</div></div><div class="foot"><span class="hbtn" data-closehelp="1">Close</span></div></div>';
    return h;
  }

  function renderOverlay() {
    var o = $('overlay');
    if (!S.overlay) { o.innerHTML = ''; return; }
    o.innerHTML = '<div class="overlay">' + (S.overlay === 'plant' ? plantHtml() : S.overlay === 'slot' ? slotHtml() : S.overlay === 'result' ? resultHtml() : S.overlay === 'confirm' ? confirmHtml() : helpHtml()) + '</div>';
    on('[data-sact]', 'click', function (e) { e.stopPropagation(); S.slotView.row = +this.getAttribute('data-sact'); slotAccept(); });
    on('[data-cyes]', 'click', function () { confirmYes(); });
    on('[data-cno]', 'click', function () { S.overlay = null; S.confirm = null; render(); });
    on('[data-prow]', 'click', function (e) { e.stopPropagation(); var i = +this.getAttribute('data-prow'), st = this.getAttribute('data-pstar'); S.plant.row = i; if (st) S.plant.star = +st; plantAccept(); });
    on('[data-pd]', 'click', function (e) { e.stopPropagation(); S.plant.row = rowIndex('plants'); plantAdjust(+this.getAttribute('data-pd')); });
    on('[data-pk]', 'click', function () { S.plant.row = rowIndex(this.getAttribute('data-pk')); plantAccept(); });
    on('[data-act-ok]', 'click', function () { S.overlay = null; render(); });
    on('[data-closehelp]', 'click', function () { S.overlay = null; render(); });
    var sel = document.querySelector('.box .sel'); if (sel) sel.scrollIntoView({ block: 'nearest' });
  }

  function renderFooter() {
    var g = S.device === 'gamepad', f = '', ov = S.panel === 'overview';
    function k(key, text) { f += '<span><b>' + key + '</b> ' + text + '</span>'; }
    if (g) { k('A', 'select'); k('B', S.panel === 'plot' && S.fromOverview ? 'back to the table' : 'back'); if (benchCraft()) k('RS ◀▶', 'pages'); if (ov) { k('RS ◀▶', 'tabs'); k('X', 'harvest all'); k('LS click', 'water all'); } k('View', 'help'); }
    else { k('Enter', 'select'); k('Ins', 'back'); k('Esc', 'close'); if (benchCraft()) k('Q / E', 'pages'); if (ov) { k('Q / E', 'tabs'); k('F', 'harvest all'); k('R', 'water all'); } k('H', 'help'); }
    $('footer').innerHTML = f;
  }

  function on(sel, ev, fn) { var n = document.querySelectorAll(sel); for (var i = 0; i < n.length; i++) n[i].addEventListener(ev, fn); }

  // ------------------------------------------------------------------------------------------ actions
  var FADE_TEXT = { plantAll: 'Planting', harvest: 'Harvesting', harvestAll: 'Harvesting', plant: 'Planting', water: 'Watering', waterAll: 'Watering', cure: 'Tending', clear: 'Clearing', fertilise: 'Fertilising', seeds: 'Working', compost: 'Working', build: 'Building', border: 'Building', upgrade: 'Building', soil: 'Working the soil', buyAnimal: 'Buying', collect: 'Collecting', slaughter: 'Saying goodbye', cureAnimal: 'Tending', fillTrough: 'Filling the trough', treat: 'Handing out treats', breed: 'Matchmaking', sellAnimal: 'Saying goodbye', droverBuy: 'Shaking hands', ration: 'Working', buyFry: 'Stocking the pond', stockFish: 'Stocking the pond', harvestFish: 'Fishing', procUpgrade: 'Building', procAdd: 'Working', procCancel: 'Working', refine: 'Working', forge: 'Working' };
  function send(op, data, fade) {
    if (S.busy) return;
    var req = data || {}; req.op = op; req.requestId = ++S.reqId;
    S.busy = { op: op, started: Date.now(), fade: !!fade };
    if (fade) { $('fade').textContent = FADE_TEXT[op] || 'Working'; $('fade').className = 'on'; setTimeout(function () { call('dis_garden_action', req); }, 450); }
    else call('dis_garden_action', req);
  }

  function setTab(id) { if (S.panel !== 'overview' || S.tab === id) return; S.tab = id; S.col = 0; S.plotIdx = 0; S.build.row = 0; sound('tab'); render(); }
  function cycleTab(d) { if (S.panel !== 'overview') return; var tb = visibleTabs(), i = 0; for (var k = 0; k < tb.length; k++) if (tb[k].id === S.tab) i = k; setTab(tb[(i + d + tb.length) % tb.length].id); }

  function openBed(index, fromOverview) {
    var p = plotsOf(S.tab)[index];
    if (!p) return;
    if (p.locked) { sound('error'); toast('Unlock with: ' + (area(S.tab).next || 'a garden upgrade')); return; }
    S.plotIdx = index; S.panel = 'plot'; S.fromOverview = !!fromOverview; S.bedRow = firstBedRow(p); sound('select'); render();
  }
  // start on the first action (not on a group header)
  function firstBedRow(p) { var r = bedRows(p); for (var i = 0; i < r.length; i++) if (r[i].act) return i; return 0; }

  function bedAccept() {
    var p = curPlot(), r = bedRows(p)[S.bedRow];
    if (!r) return;
    if (r.hdr) { S.grp[r.g.id] = !r.open; sound('select'); render(); return; }
    var x = r.act;
    if (x.dis) { sound('error'); toast(x.why || 'Not possible right now.'); return; }
    if (x.confirm) { S.confirm = { text: 'Clear ' + plotTitle(p).toLowerCase() + '? The plants are removed without any yield.', op: 'clear', data: { area: p.area, index: p.index, slot: -1 } }; S.overlay = 'confirm'; sound('select'); render(); return; }
    if (x.id === 'plant') { openPlant(p); return; }
    if (x.id === 'plantall') { openPlant(p, -1); return; }
    if (x.id === 'slot') { openSlot(p, x.slot); return; }
    if (x.id === 'harvest') send('harvest', { area: p.area, index: p.index }, true);
    else if (x.id === 'water') send('water', { area: p.area, index: p.index }, true);
    else if (x.id === 'cure') send('cure', { area: p.area, index: p.index, problem: x.problem }, true);
    else if (x.id === 'fertilise') send('fertilise', { area: p.area, index: p.index, fertiliser: x.fert }, false);
    else if (x.id === 'clear') send('clear', { area: p.area, index: p.index }, true);
    else if (x.id === 'build') send('build', { area: p.area, index: p.index }, true);
    else if (x.id === 'border') send('border', { area: p.area, index: p.index, border: x.border }, true);
    else if (x.id === 'soil') send('soil', { area: p.area, index: p.index }, true);
  }
  // left/right in the bed list: open/close the group under the cursor (from an action: jump to its header)
  function bedSide(d) {
    var rows = bedRows(curPlot()), r = rows[S.bedRow];
    if (!r) return;
    if (r.hdr) { if (r.open !== (d > 0)) { S.grp[r.g.id] = d > 0; sound('select'); render(); } return; }
    if (d < 0 && r.ind) { for (var i = S.bedRow; i >= 0; i--) if (rows[i].hdr) { S.bedRow = i; sound('select'); render(); return; } }
  }

  // slot menu (garden block 2): plant here / harvest this slot / clear this slot
  function slotActs(p, s) {
    var acts = [];
    if (!s) return acts;
    if (s.ripe) acts.push({ id: 'harvest', label: 'Harvest this patch' });
    if (!s.crop || s.withered) acts.push({ id: 'plant', label: s.withered ? 'Clear and plant again...' : 'Plant here...' });
    if (s.crop) acts.push({ id: 'clear', label: s.withered ? 'Clear the dead plants' : 'Clear this patch' });
    return acts;
  }
  function curSlot() { var p = curPlot(); if (!p || !S.slotView) return null; var sl = p.slots || []; for (var i = 0; i < sl.length; i++) if (sl[i].slot === S.slotView.slot) return sl[i]; return null; }
  function openSlot(p, slot) {
    S.slotView = { slot: slot, row: 0 }; S.overlay = 'slot'; sound('select'); render();
  }
  function slotHtml() {
    var p = curPlot(), s = curSlot(), acts = slotActs(p, s), V = S.slotView, c = s && crop(s.crop);
    V.row = clamp(V.row, 0, Math.max(0, acts.length - 1));
    var h = '<div class="box"><h3>' + esc(plotTitle(p)) + ' · ' + esc(s ? slotLabel(p, s) : 'Patch') + '</h3><div class="body"><div class="detail">';
    if (s && s.crop) {
      h += '<div class="sub">' + esc(s.cropName) + ' · seeds ' + pips(s.seedStar) + ' · ' + s.plants + ' plant' + (s.plants !== 1 ? 's' : '') + (s.plants < s.plantsStart ? ' <span class="bad">(' + (s.plantsStart - s.plants) + ' died)</span>' : '') + '</div>';
      h += '<div class="kv"><span>Stage</span><span>' + slotState(s) + '</span></div>';
      if (!s.ripe && !s.withered) h += s.timing ? timingRows(s) : '<div class="kv"><span>Ripe in</span><span>about ' + hours(s.hoursLeft) + '</span></div>';
      if (s.frost) h += '<div class="kv"><span>Frost</span><span class="bad">freezing - harvest or clear it</span></div>';
      h += '<div class="kv"><span>Fertiliser</span><span>' + (s.fertiliser ? esc((fert(s.fertiliser) || {}).name || s.fertiliser) : '<span class="dim">none</span>') + '</span></div>';
      if (c && c.maxHarvests !== 1) h += '<div class="kv"><span>Harvests</span><span>' + (s.harvestsDone || 0) + (c.maxHarvests === 0 ? ' · regrows' : ' of ' + c.maxHarvests) + '</span></div>';
      if (!s.withered) h += '<div class="kv"><span>Expected</span><span>' + expectedStars(s.mu) + '</span></div>';
    } else h += '<div class="sub">This patch is free (2 plants). Big crops need the whole row.</div>';
    h += '</div><div class="list">';
    if (!acts.length) h += '<div class="row off"><span class="grow">Nothing to do here right now.</span></div>';
    acts.forEach(function (x, i) { h += '<div class="act' + (i === V.row ? ' sel' : '') + '" data-sact="' + i + '"><span class="grow">' + esc(x.label) + '</span></div>'; });
    h += '</div></div><div class="foot">' + (S.device === 'gamepad' ? '<span><b>A</b> select</span><span><b>B</b> back</span>' : '<span><b>Enter</b> select</span><span><b>Ins</b> back</span>') + '</div></div>';
    return h;
  }
  function slotAccept() {
    var p = curPlot(), s = curSlot(), x = slotActs(p, s)[S.slotView.row];
    if (!x) { sound('error'); return; }
    if (x.id === 'harvest') { S.overlay = null; send('harvest', { area: p.area, index: p.index, slot: s.slot }, true); return; }
    if (x.id === 'plant') { openPlant(p, s.slot); return; }
    if (x.id === 'clear') { S.confirm = { text: 'Clear ' + slotLabel(p, s).toLowerCase() + ' of ' + plotTitle(p).toLowerCase() + '? ' + (s.withered ? 'The dead plants are removed.' : 'The plants are removed without any yield.'), op: 'clear', data: { area: p.area, index: p.index, slot: s.slot } }; S.overlay = 'confirm'; sound('select'); render(); }
  }

  // slot: undefined = whole plot (fields), -1 = every free slot of the bed, >= 0 = this slot
  function openPlant(p, slot) {
    var a = area(p.area);
    S.plant = { area: p.area, index: p.index, row: 0, star: 1, crop: null, chosenStar: 1, plants: a.capacity, fert: null, open: {}, slot: p.slotted ? (slot == null ? -1 : slot) : null, free: p.freeSlots || 0 };
    var gs = plantGroups(), best = null, bestN = -1, nCrops = 0;
    gs.forEach(function (g) { nCrops += g.list.length; g.list.forEach(function (c) { var t = total(c.seeds); if (!cropBlock(c) && t > bestN) { bestN = t; best = c; } }); });
    gs.forEach(function (g) { if (nCrops <= 6 || (best && g.cat === (best.category || 'other'))) S.plant.open[g.cat] = true; });
    if (best) {   // preselect the crop with the most seeds and its most common star: A on PLANT plants right away
      var m = -1; for (var k = 0; k < 5; k++) if (best.seeds[k] > m) { m = best.seeds[k]; S.plant.star = k + 1; }
      S.plant.crop = best.id; S.plant.chosenStar = S.plant.star; S.plant.plants = Math.min(a.capacity, m);
      var rows = plantRows(); for (var i = 0; i < rows.length; i++) if (rows[i].kind === 'crop' && rows[i].c.id === best.id) S.plant.row = i;
    }
    S.overlay = 'plant'; sound('select'); render();
  }

  function plantAccept() {
    var P = S.plant, rows = plantRows(), r = rows[P.row];
    if (!r) return;
    if (r.kind === 'grp') { P.open[r.g.cat] = !r.open; sound('select'); render(); return; }
    if (r.kind === 'crop') {
      var c = r.c, block = cropBlock(c);
      if (block) { sound('error'); toast(block); return; }
      if (!seedsOf(c, P.star)) { sound('error'); toast('No ' + c.seedName + ' ' + starTxt(P.star) + '.'); return; }
      P.crop = c.id; P.chosenStar = P.star;
      P.plants = Math.min(area(P.area).capacity, seedsOf(c, P.star));
      P.row = rowIndex('go'); sound('select'); render(); return;
    }
    if (r.kind === 'fert') { cycleFert(1); return; }
    if (r.kind === 'plants') { P.row = rowIndex('go'); render(); return; }
    var c2 = crop(P.crop);
    if (!c2) { sound('error'); toast('Choose seeds first.'); return; }
    var needSeeds = P.slot != null ? (c2.slotPlants || 2) : P.plants;
    if (seedsOf(c2, P.chosenStar) < needSeeds) { sound('error'); toast('Not enough ' + c2.seedName + ' ' + starTxt(P.chosenStar) + '.'); return; }
    var f = P.fert ? fert(P.fert) : null;
    if (f && f.have < f.units) { sound('error'); toast('Not enough ' + f.name + '.'); return; }
    if (P.slot != null) {
      if (P.slot < 0) send('plantAll', { area: P.area, index: P.index, crop: P.crop, star: P.chosenStar, fertiliser: P.fert || '' }, true);
      else send('plant', { area: P.area, index: P.index, slot: P.slot, crop: P.crop, star: P.chosenStar, fertiliser: P.fert || '' }, true);
      return;
    }
    send('plant', { area: P.area, plots: [P.index], crop: P.crop, star: P.chosenStar, plants: P.plants, fertiliser: P.fert || '' }, true);
  }

  // moving onto a crop: keep the star if there are seeds of it, otherwise take the star with the most seeds
  function snapStar() {
    var P = S.plant, r = plantRows()[P.row];
    if (!r || r.kind !== 'crop' || seedsOf(r.c, P.star)) return;
    var m = 0; for (var k = 0; k < 5; k++) if ((r.c.seeds[k] || 0) > m) { m = r.c.seeds[k]; P.star = k + 1; }
  }

  function cycleFert(d) {
    var P = S.plant, list = [null].concat((S.st.fertilisers || []).map(function (f) { return f.id; })), i = list.indexOf(P.fert);
    P.fert = list[(i + d + list.length) % list.length]; sound('select'); render();
  }

  function plantAdjust(d) {
    var P = S.plant, r = plantRows()[P.row];
    if (!r) return;
    if (r.kind === 'grp') { if (r.open !== (d > 0)) { P.open[r.g.cat] = d > 0; sound('select'); render(); } return; }
    if (r.kind === 'crop') { P.star = clamp(P.star + d, 1, 6); render(); return; }
    if (r.kind === 'plants') { P.plants = clamp(P.plants + d, 1, area(P.area).capacity); sound('select'); render(); return; }
    if (r.kind === 'fert') cycleFert(d);
  }

  function makeSeeds() {
    var c = seedRows()[S.seeds.row];
    if (!S.st.seedTable.unlocked || !c) { sound('error'); return; }
    send('seeds', { crop: c.id, star: S.seeds.star, batches: S.seeds.batches }, true);
  }
  function makeCompost() {
    var r = (S.st.compost.sources || [])[S.compost.row];
    if (!S.st.compost.unlocked || !r) { sound('error'); return; }
    send('compost', { source: r.id, batches: S.compost.batches }, false);
  }

  function close() { if (S.busy) return; S.overlay = null; call('dis_garden_close', {}); }
  // B on the top level: the bed panel returns to the shed when it was opened from there, everything else closes
  function back() {
    if (S.panel === 'plot' && S.fromOverview) { S.panel = 'overview'; S.fromOverview = false; sound('back'); render(); return; }
    close();
  }

  function act(a) {
    if (!S.open || S.busy) return;
    if (a === 'close') { close(); return; }
    if (a === 'help') { S.overlay = S.overlay === 'help' ? null : (S.overlay || 'help'); render(); return; }
    if (a === 'scrollUp' || a === 'scrollDown') { var el = document.querySelector('.box .pright') || document.querySelector('.box .body') || $('detail') || $('plotList'); if (el) el.scrollTop += a === "scrollUp" ? -150 : 150; return; }
    if (S.overlay === 'help') { if (a === 'back' || a === 'accept') { S.overlay = null; render(); } return; }
    if (S.overlay === 'result') { if (a === 'back' || a === 'accept') { S.overlay = null; render(); } return; }
    if (S.overlay === 'confirm') { if (a === 'accept') confirmYes(); else if (a === 'back') { S.overlay = null; S.confirm = null; sound('back'); render(); } return; }
    if (S.overlay === 'slot') {
      var na2 = slotActs(curPlot(), curSlot()).length;
      if (a === 'up' || a === 'down') { if (na2) { S.slotView.row = (S.slotView.row + (a === 'up' ? -1 : 1) + na2) % na2; sound('select'); render(); } }
      else if (a === 'accept') slotAccept();
      else if (a === 'back' || a === 'left') { S.overlay = null; S.slotView = null; sound('back'); render(); }
      return;
    }
    if (S.overlay === 'plant') {
      var P = S.plant, rows = plantRows().length;
      if (a === 'up' || a === 'down') { P.row = clamp(P.row + (a === 'up' ? -1 : 1), 0, rows - 1); snapStar(); render(); }
      else if (a === 'left' || a === 'minus') plantAdjust(-1);
      else if (a === 'right' || a === 'plus') plantAdjust(1);
      else if (a.indexOf('star') === 0) { var rr = plantRows()[P.row]; P.star = +a.slice(4); if (rr && rr.kind === 'crop') plantAccept(); else render(); }
      else if (a === 'accept' || a === 'cook') plantAccept();
      else if (a === 'back') { S.overlay = S.plant && S.plant.slot >= 0 && S.slotView ? 'slot' : null; sound('back'); render(); }
      return;
    }
    if (S.panel === 'plot') {
      var nb = bedRows(curPlot()).length;
      if (a === 'up' || a === 'down') { if (nb) { S.bedRow = (S.bedRow + (a === 'up' ? -1 : 1) + nb) % nb; sound('select'); render(); } }
      else if (a === 'left') bedSide(-1);
      else if (a === 'right') bedSide(1);
      else if (a === 'accept') bedAccept();
      else if (a === 'back') back();
      return;
    }
    if (S.panel === 'site') {
      if (a === 'accept') buySite();
      else if (a === 'back') close();
      return;
    }
    if (S.panel === 'overview') {
      if (a === 'tabPrev') { cycleTab(-1); return; }
      if (a === 'tabNext') { cycleTab(1); return; }
      if (a === 'autofill') { send('harvestAll', {}, true); return; }
      if (a === 'filter' || a === 'water') { send('waterAll', {}, true); return; }
      if (isPlotTab()) {
        var n = plotsOf(S.tab).length;
        if (a === 'up' || a === 'down') { if (n) { S.plotIdx = (S.plotIdx + (a === 'up' ? -1 : 1) + n) % n; sound('select'); render(); } }
        else if (a === 'accept' || a === 'right') openBed(S.plotIdx, true);
        else if (a === 'left') cycleTab(-1);
        else if (a === 'back') close();
        return;
      }
      // build tab (garden upgrades)
      var nu = buildRows().length;
      if (a === 'up' || a === 'down') { if (nu) { S.build.row = (S.build.row + (a === 'up' ? -1 : 1) + nu) % nu; render(); } }
      else if (a === 'left' || a === 'right') cycleTab(a === 'left' ? -1 : 1);
      else if (a === 'accept') buyUpgrade();
      else if (a === 'back') close();
      return;
    }
    if (S.panel === 'seeds') {
      var rows2 = seedRows().length;
      if (a === 'up' || a === 'down') {
        if (S.seeds.focus === 0 && rows2) { var nr = S.seeds.row + (a === 'up' ? -1 : 1); if (nr >= rows2) S.seeds.focus = 1; else S.seeds.row = Math.max(0, nr); }
        else { var nf = S.seeds.focus + (a === 'up' ? -1 : 1); S.seeds.focus = clamp(nf, rows2 ? 0 : 1, 2); }
        render();
      } else if (a === 'left' || a === 'right' || a === 'plus' || a === 'minus') {
        var d = (a === 'left' || a === 'minus') ? -1 : 1;
        if (S.seeds.focus === 0) S.seeds.star = clamp(S.seeds.star + d, 1, 5); else S.seeds.batches += d;
        render();
      } else if (a.indexOf('star') === 0) { S.seeds.star = +a.slice(4); render(); }
      else if (a === 'accept') { if (S.seeds.focus === 2) makeSeeds(); else { S.seeds.focus = 2; render(); } }
      else if (a === 'back') close();
      return;
    }
    if (S.panel === 'station') {
      if (benchCraft() && (a === 'tabPrev' || a === 'tabNext')) { benchCycle(a === 'tabPrev' ? -1 : 1); return; }
      var nq = procRows().length;
      if (a === 'up' || a === 'down') { if (nq) { S.proc.row = (S.proc.row + (a === 'up' ? -1 : 1) + nq) % nq; S.proc.qty = 1; sound('select'); render(); } }
      else if (a === 'left' || a === 'minus') procAdjust(-1);
      else if (a === 'right' || a === 'plus') procAdjust(1);
      else if (a === 'accept' || a === 'cook') procAccept();
      else if (a === 'back') close();
      return;
    }
    if (S.panel === 'terrace') {
      var nt = terraceStones().length;
      if (a === 'up' || a === 'down') { if (nt) { S.terrace.row = (S.terrace.row + (a === 'up' ? -1 : 1) + nt) % nt; S.terrace.sure = ''; sound('select'); render(); } }
      else if (a === 'accept') terraceGo();
      else if (a === 'back') { if (S.terraceFromTable) { S.terraceFromTable = false; S.panel = 'overview'; S.tab = 'b_yard'; sound('select'); render(); } else close(); }
      return;
    }
    if (S.panel === 'pond') {
      var np = pondRows().length;
      if (a === 'up' || a === 'down') { if (np) { S.pond.row = (S.pond.row + (a === 'up' ? -1 : 1) + np) % np; render(); } }
      else if (a === 'accept') pondAction();
      else if (a === 'back') close();
      return;
    }
    if (S.panel === 'animals') {
      var A = S.animals, na = animalRows().length, nacts = animalActions(animalRows()[A.row]).length;
      if (A.col === 0) {
        if (a === 'up' || a === 'down') { if (na) { A.row = (A.row + (a === 'up' ? -1 : 1) + na) % na; A.act = 0; render(); } }
        else if (a === 'accept' || a === 'right') { if (nacts) { A.col = 1; A.act = 0; render(); } }
        else if (a === 'back') close();
      } else {
        if (a === 'up' || a === 'down') { if (nacts) { A.act = (A.act + (a === 'up' ? -1 : 1) + nacts) % nacts; render(); } }
        else if (a === 'accept') animalAction();
        else if (a === 'left' || a === 'back') { A.col = 0; render(); }
      }
      return;
    }
    // compost
    var rows3 = (S.st.compost.sources || []).length;
    if (a === 'up' || a === 'down') { if (rows3) { S.compost.row = clamp(S.compost.row + (a === 'up' ? -1 : 1), 0, rows3 - 1); render(); } }
    else if (a === 'left' || a === 'right' || a === 'plus' || a === 'minus') { S.compost.batches += (a === 'left' || a === 'minus') ? -1 : 1; render(); }
    else if (a === 'accept') makeCompost();
    else if (a === 'back') close();
  }

  // ------------------------------------------------------------------------------------------ input with repeat
  var held = {}, REPEATABLE = { up: 1, down: 1, left: 1, right: 1, plus: 1, minus: 1, scrollUp: 1, scrollDown: 1 };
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
  function finish(fn) {
    var b = S.busy, wait = b && b.fade ? Math.max(0, FADE_MIN_MS - (Date.now() - b.started)) : 0;
    setTimeout(function () { S.busy = null; fn(); $('fade').className = ''; render(); }, wait);
  }

  function receive(type, data) {
    // 10.12.: the page starts invisible (class 'boot') so nothing flashes while Prisma creates the view at game start
    if (/\.init$/.test(type)) document.body.classList.remove('boot');
    try {
      if (type === 'garden.init') return onInit(data);
      if (type === 'garden.close') { S.open = false; releaseAll(); $('wrap').className = ''; S.overlay = null; S.busy = null; $('fade').className = ''; return; }
      if (!S.open) return;
      if (type === 'garden.state') { S.st = data; render(); return; }
      if (type === 'garden.result') {
        finish(function () {
          if (data.state) S.st = data.state;
          var r = data.result || {}, op = data.op;
          if (!r.ok) { toast((r.messages || []).join(' ') || 'Not possible.'); return; }
          if (op === 'plant' || op === 'plantAll' || op === 'clear') { S.overlay = null; S.slotView = null; }
          if (S.panel === 'plot') S.bedRow = firstBedRow(curPlot());   // the bed changed: start on its first action again
          if (op === 'harvest' || op === 'harvestAll') {
            S.slotView = null;
            S.result = { title: op === 'harvestAll' ? 'Harvest · ' + (r.plots || 0) + ' plot' + (r.plots === 1 ? '' : 's') : r.slots > 1 ? 'Harvest · ' + r.slots + ' patches' : 'Harvest', gained: r.gained, messages: r.messages, levelUp: r.levelUp, minutes: r.minutes };
            S.overlay = 'result';
          } else toast((r.messages || []).join(' '), true);
        });
      }
    } catch (e) { log('receive ' + type + ' failed: ' + e + ' ' + (e.stack || '')); }
  }

  function onInit(d) {
    S.open = true; S.st = d; setDevice((d.input && d.input.device) || 'kbm');
    S.overlay = null; S.busy = null; S.col = 0; S.fromOverview = false; S.terraceFromTable = false;
    var f = d.focus || {}, panel = f.panel;
    if (!panel) panel = f.index >= 0 ? 'plot' : f.upgrade ? 'site' : (f.mode === 'seeds' || f.mode === 'compost' || f.mode === 'animals' || f.mode === 'pond') ? f.mode : (f.mode === 'smelter' || f.mode === 'stonemason' || f.mode === 'toolbench') ? 'station' : 'overview';
    if (panel === 'terrace') { S.terrace = { row: 0, sure: '' }; terraceStones().forEach(function (t, i) { if (t.current) S.terrace.row = i; }); }
    if (panel === 'station') { S.proc = { row: 0, qty: 1 }; S.bench = 'tools'; }
    if (panel === 'animals') { S.housing = f.housing || ''; S.animals = { row: 0, col: 0, act: 0 }; }
    S.panel = panel;
    if (panel === 'plot') { S.tab = f.area || 'bed'; S.plotIdx = Math.max(0, f.index); S.bedRow = firstBedRow(curPlot()); }
    else if (panel === 'site') S.site = f.upgrade || '';
    else if (panel === 'overview') { S.build.row = 0; S.tab = f.mode === 'build' ? BUILD_TABS[0].id : (PLOT_AREAS[f.area] ? f.area : 'bed'); S.plotIdx = 0; }
    $('fade').className = ''; $('wrap').className = 'open';
    render();
  }

  $('btnClose').addEventListener('click', function () { close(); });
  $('btnHelp').addEventListener('click', function () { act('help'); });
  document.addEventListener('contextmenu', function (e) { e.preventDefault(); if (S.open) act('back'); });
  window.addEventListener('blur', releaseAll);
  window.onerror = function (msg, src, line) { log('JS error: ' + msg + ' (line ' + line + ')'); };
  window.DIS = { receive: receive, input: input, _state: S };
  call('dis_garden_ready', {});
})();
