// "Understand" node of the DeskBuddy voice workflow (copied into the workflow by build.py).
//
// Reminders, the water count and the clock are handled here with plain rules,
// so they give the same exact result with any language model: small local
// models get dates and JSON wrong too often. Anything else is passed to the
// LLM as an ordinary chat question.
//
// Output: { transcript, mode: 'direct' | 'llm', reply, emotion, add[], cancel[], cancelAll, events[], llmBody }
const cfg = $('Config').first().json;
const transcript = String($('Speech to text').first().json.text || '').trim();
const ctx = $('Load context').first().json;
const wx = $('Weather').first().json || {};
const now = DateTime.now().setZone(cfg.tz);
const WAKE = cfg.wakeHour ?? 7, SLEEP = cfg.sleepHour ?? 23;
const pending = ctx.reminders || [];
const pendingCount = Number(ctx.reminder_count ?? pending.length);

// ------------------------------------------------------------------ text helpers
const ONES = { one: 1, two: 2, three: 3, four: 4, five: 5, six: 6, seven: 7, eight: 8, nine: 9 };
const TENS = { twenty: 20, thirty: 30, forty: 40, fifty: 50 };
const NUMS = { zero: 0, ...ONES, ten: 10, eleven: 11, twelve: 12, thirteen: 13, fourteen: 14, fifteen: 15, sixteen: 16,
  seventeen: 17, eighteen: 18, nineteen: 19, ...TENS, sixty: 60, ninety: 90 };
const WEEKDAYS = ['monday', 'tuesday', 'wednesday', 'thursday', 'friday', 'saturday', 'sunday'];

// lower case, "p.m." -> "pm", "5.30" -> "5:30", number words -> digits, punctuation out
function normalize(s) {
  let t = s.toLowerCase().replace(/[‘’]/g, "'");
  t = t.replace(/\b([ap])\.\s?m\b\.?/g, '$1m');
  t = t.replace(/(\d)\.(\d\d)\b/g, '$1:$2');
  t = t.replace(/o'?\s?clock/g, 'oclock');
  t = t.replace(/[^a-z0-9:' ]+/g, ' ');
  t = t.replace(/\b(twenty|thirty|forty|fifty)\s(one|two|three|four|five|six|seven|eight|nine)\b/g,
    (m, a, b) => String(TENS[a] + ONES[b]));
  t = t.replace(new RegExp('\\b(' + Object.keys(NUMS).join('|') + ')\\b', 'g'), m => String(NUMS[m]));
  t = t.replace(/\b(\d{1,2}) (\d{2}) ?(am|pm)\b/g, '$1:$2 $3');   // "6 30 pm"
  return t.replace(/\s+/g, ' ').trim();
}
const n = normalize(transcript);
let rest = n;   // what is left after the time words are taken out: the task
const take = re => {
  const m = rest.match(re);
  if (m) rest = (rest.slice(0, m.index) + ' ' + rest.slice(m.index + m[0].length)).replace(/\s+/g, ' ').trim();
  return m;
};

const fmtTime = t => t.toFormat(t.minute ? 'h:mm a' : 'h a');
const dayDiff = t => Math.round(t.startOf('day').diff(now.startOf('day'), 'days').days);
function fmtDay(t) {
  const d = dayDiff(t);
  return d === 0 ? '' : d === 1 ? ' tomorrow' : d < 7 ? ' on ' + t.toFormat('cccc') : ' on ' + t.toFormat('d LLLL');
}
function fmtRepeat(mins, t) {
  if (mins === 1440) return 'every day at ' + fmtTime(t);
  if (mins === 10080) return 'every ' + t.toFormat('cccc') + ' at ' + fmtTime(t);
  if (mins === 60) return 'every hour';
  if (mins % 60 === 0) return `every ${mins / 60} hours`;
  return `every ${mins} minutes`;
}
const describe = (t, repeat) => repeat ? fmtRepeat(repeat, t) : 'at ' + fmtTime(t) + fmtDay(t);
const lowerFirst = s => s && /^[A-Z][a-z]/.test(s) && !/^I\b/.test(s) ? s[0].toLowerCase() + s.slice(1) : s;
const toYou = s => s.replace(/\bmy\b/gi, 'your').replace(/\bi am\b|\bi'm\b/gi, "you're").replace(/\b(i|me)\b/gi, 'you')
  .replace(/\bmyself\b/gi, 'yourself');

// ------------------------------------------------------------------ when?
function parseWhen() {
  let repeat = null, delta = null, dayOff = null, weekday = null, part = null, clock = null, daily = false, m;

  if ((m = take(/\b(?:every|each) (\d+) (minute|min|hour|hr)s?\b/))) repeat = +m[1] * (/^h/.test(m[2]) ? 60 : 1);
  else if (take(/\b(?:every|each) half an? hour\b/)) repeat = 30;
  else if (take(/\b(every hour|each hour|hourly|once an hour)\b/)) repeat = 60;
  else if ((m = take(/\b(?:every|each) (?:single )?(day|morning|afternoon|evening|night)\b|\b(?:daily|everyday)\b/))) {
    repeat = 1440; daily = true;
    if (m[1] && m[1] !== 'day') part = m[1];
  } else if ((m = take(/\b(?:every|each) (monday|tuesday|wednesday|thursday|friday|saturday|sunday)\b/))) {
    repeat = 10080; weekday = m[1];
  } else if (take(/\b(every week|each week|weekly)\b/)) repeat = 10080;

  if ((m = take(/\b(?:in|after) (\d+|a|an) (minute|min|hour|hr|day)s?(?: and (?:(a half)|(\d+) (?:minute|min)s?))?\b/))) {
    const q = /^\d/.test(m[1]) ? +m[1] : 1;
    delta = /^h/.test(m[2]) ? q * 60 : /^d/.test(m[2]) ? q * 1440 : q;
    if (m[3] && /^h/.test(m[2])) delta += 30;
    if (m[4]) delta += +m[4];
  } else if (take(/\b(?:in|after) half an? hour\b/)) delta = 30;
  else if ((m = take(/\b(?:in|after) (?:a )?(couple of|few) (minute|hour)s\b/))) delta = (m[1] === 'few' ? 3 : 2) * (m[2] === 'hour' ? 60 : 1);
  else if ((m = take(/\b(\d+) (minute|min|hour|hr)s? (?:from now|later)\b/))) delta = +m[1] * (/^h/.test(m[2]) ? 60 : 1);

  if (take(/\b(the )?day after tomorrow\b/)) dayOff = 2;
  else if (take(/\btomorrow\b/)) dayOff = 1;
  else if ((m = take(/\b(today|tonight|this (morning|afternoon|evening))\b/))) {
    dayOff = 0;
    part = m[1] === 'tonight' ? 'night' : (m[2] || part);
  }
  if (!weekday && (m = take(/\b(?:on |next |this |coming )?(monday|tuesday|wednesday|thursday|friday|saturday|sunday)\b/))) weekday = m[1];
  if ((m = take(/\b(?:in the |at )(morning|afternoon|evening|night)\b/))) part = part || m[1];

  const pre = '(?:at |by |around |about |for )?';
  if (take(new RegExp('\\b' + pre + '(noon|midday)\\b'))) clock = { h: 12, mi: 0, exact: true };
  else if (take(new RegExp('\\b' + pre + 'midnight\\b'))) clock = { h: 0, mi: 0, exact: true };
  else if ((m = take(new RegExp('\\b' + pre + 'half past (\\d{1,2}) ?(am|pm)?\\b')))) clock = { h: +m[1], mi: 30, ap: m[2] };
  else if ((m = take(new RegExp('\\b' + pre + 'quarter past (\\d{1,2}) ?(am|pm)?\\b')))) clock = { h: +m[1], mi: 15, ap: m[2] };
  else if ((m = take(new RegExp('\\b' + pre + 'quarter to (\\d{1,2}) ?(am|pm)?\\b')))) clock = { h: (+m[1] + 11) % 12 || 12, mi: 45, ap: m[2] };
  else if ((m = take(new RegExp('\\b' + pre + '(\\d{1,2})(?::(\\d{2}))? ?(am|pm)\\b')))) clock = { h: +m[1], mi: +(m[2] || 0), ap: m[3] };
  else if ((m = take(/\b(?:at|by|around) (\d{1,2})(?::(\d{2}))?(?: oclock)?\b/))) clock = { h: +m[1], mi: +(m[2] || 0) };
  else if ((m = take(/\b(?:for |about )?(\d{1,2}) oclock\b/))) clock = { h: +m[1], mi: 0 };
  else if ((m = take(/\b(?:for |about )?(\d{1,2}):(\d{2})\b/))) clock = { h: +m[1], mi: +m[2] };
  if (clock && (clock.h > 23 || clock.mi > 59)) clock = null;
  if (clock && clock.ap && clock.h > 12) delete clock.ap;

  // which hours of the day the clock words can mean
  const hoursFor = c => {
    if (c.exact || c.h > 12 || c.h === 0) return [c.h];
    if (c.ap) return [c.ap === 'pm' ? (c.h % 12) + 12 : c.h % 12];
    if (part === 'morning') return [c.h % 12];
    if (part === 'night') return [c.h === 12 ? 0 : c.h < 6 ? c.h : c.h + 12];
    if (part) return [(c.h % 12) + 12];
    if (daily) return [c.h >= WAKE && c.h < 12 ? c.h : (c.h % 12) + 12];   // "every day at 9" = 9 in the morning
    return [c.h % 12, (c.h % 12) + 12];                                   // "at 5": whichever comes next while awake
  };
  const awake = h => (WAKE < SLEEP ? h >= WAKE && h < SLEEP : h >= WAKE || h < SLEEP);
  const nextAt = c => {
    let day0 = now.startOf('day');
    if (dayOff !== null) day0 = day0.plus({ days: dayOff });
    if (weekday) day0 = now.startOf('day').plus({ days: (WEEKDAYS.indexOf(weekday) + 1 - now.weekday + 7) % 7 });
    const hours = hoursFor(c), cands = [];
    for (let d = 0; d < 3; d++)
      for (const h of hours) cands.push(day0.plus({ days: weekday ? d * 7 : d }).set({ hour: h, minute: c.mi }));
    const future = cands.sort((a, b) => a - b).filter(t => t > now);
    return hours.length > 1 ? (future.find(t => awake(t.hour)) || future[0]) : future[0];
  };

  let due = null;
  if (delta !== null) due = now.plus({ minutes: delta });
  else if (clock) due = nextAt(clock);
  else if (repeat && repeat < 1440) due = now.plus({ minutes: repeat });
  else if (dayOff !== null || weekday || repeat) due = nextAt({ h: 9, mi: 0, exact: true });   // a day but no time: 9 in the morning
  return { due, repeat, relative: delta !== null ? delta : null };
}

// ------------------------------------------------------------------ what?
function taskText() {
  let t = ' ' + rest + ' ';
  t = t.replace(/\b(hey |hi |ok |okay )?(buddy|jarvis)\b/g, ' ');
  t = t.replace(/\b(please|can you|could you|would you|will you|i want you to|i need you to|i'd like you to)\b/g, ' ');
  const wake = /\bwake me\b/.test(t);
  t = t.replace(/\b(remind (me|us)|set (a|an|the) (reminder|alarm|timer)|add (a|an) reminder|create (a|an) reminder|wake me up|wake me)\b/, ' ');
  t = t.replace(/\s+/g, ' ').trim();
  for (let i = 0; i < 3; i++) t = t.replace(/^(to|that|about|for|of|and|a reminder|reminder)\b\s*/, '').replace(/\s*\b(at|on|by|and|to|for)$/, '');
  if (!t) return wake ? 'Wake up' : '';
  // give names back their capital letters, as far as the transcript had them
  const original = {};
  for (const w of transcript.split(/[^A-Za-z0-9']+/)) if (/[A-Z]/.test(w) && !(w.toLowerCase() in original)) original[w.toLowerCase()] = w;
  const first = transcript.split(/[^A-Za-z0-9']+/).filter(Boolean)[0] || '';
  t = t.split(' ').map(w => (w in original && original[w] !== first ? original[w] : w)).join(' ');
  return (t[0].toUpperCase() + t.slice(1)).slice(0, 150);
}

// ------------------------------------------------------------------ intents
const out = { transcript, mode: 'direct', reply: '', emotion: 'neutral', add: [], cancel: [], cancelAll: false, events: [] };
const remindersSpoken = () => pending.slice(0, 4).map(r =>
  `${lowerFirst(r.text)} ${describe(DateTime.fromISO(r.due_iso, { zone: cfg.tz }), r.repeat_minutes)}`).join(', ') +
  (pendingCount > 4 ? `, and ${pendingCount - 4} more` : '');

const isAdd = /\b(remind (me|us)|set (a|an|the) (reminder|alarm|timer)|add (a|an) reminder|create (a|an) reminder|wake me)\b/.test(n);
const isCancel = /\b(cancel|delete|remove|clear|forget|stop|drop)\b/.test(n) && /\b(reminders?|alarms?|everything)\b/.test(n);
const isList = !isAdd && !isCancel && /\breminders?\b/.test(n) && /\b(what|which|any|list|tell|show|do i have|read|how many|my)\b/.test(n);
const isWaterAsk = /\b(how much|how many)\b.*\b(water|glass|glasses)\b/.test(n);
const isWaterLog = !isWaterAsk && /\b(i (just )?(drank|had|finished)|log|record)\b.*\b(water|glass)\b/.test(n);
const isTime = /\bwhat('s| is)? the time\b|\bwhat time is it\b|\bwhat's the time\b|\btime now\b|\bcurrent time\b/.test(n);
const isDate = /\bwhat('s| is)? (the |today's )?date\b|\bwhat day is (it|today)\b|\bwhat's the day\b|\btoday's date\b/.test(n);

if (!n) {
  out.reply = "Sorry, I didn't catch that. Please say it again.";
} else if (isCancel) {
  const stop = new Set(('cancel delete remove clear forget stop drop the my a an to about for please that of reminder reminders ' +
    'alarm alarms one it and buddy hey can you could').split(' '));
  const words = n.split(' ').filter(w => w.length > 1 && !stop.has(w));
  if (!pendingCount) out.reply = 'You have no reminders to cancel.';
  else if (/\b(all|every|everything)\b/.test(n)) {
    out.cancelAll = true;
    out.reply = pendingCount === 1 ? 'Okay, I cancelled your reminder.' : `Okay, I cancelled all ${pendingCount} reminders.`;
  } else {
    let picked = [];
    if (/\b(last|latest|previous|newest)\b/.test(n)) picked = [pending.reduce((a, b) => (b.id > a.id ? b : a))];
    else if (!words.length && pending.length === 1) picked = [pending[0]];
    else {
      const score = r => words.filter(w => new RegExp('\\b' + w.replace(/'/g, "'?") + '\\b', 'i').test(r.text)).length;
      const best = Math.max(0, ...pending.map(score));
      if (best > 0) picked = pending.filter(r => score(r) === best);
    }
    const sameText = picked.every(r => r.text.toLowerCase() === picked[0].text.toLowerCase());
    if (!picked.length && !words.length) out.reply = `Which one? You have: ${remindersSpoken()}.`;
    else if (!picked.length) out.reply = `I couldn't find that reminder. You have: ${remindersSpoken()}.`;
    else if (!sameText) out.reply = `Which one? You have: ${remindersSpoken()}.`;
    else {
      out.cancel = picked.map(r => r.id);
      out.reply = `Okay, I cancelled the reminder to ${toYou(lowerFirst(picked[0].text))}.`;
    }
  }
} else if (isAdd) {
  const when = parseWhen();
  const task = taskText() || 'Reminder';
  if (!when.due) {
    out.reply = `When should I remind you? Say it like: remind me to ${task === 'Reminder' ? 'call the bank' : toYou(lowerFirst(task))} at 5 pm.`;
  } else if (pending.some(r => r.text.toLowerCase() === task.toLowerCase() &&
             Math.abs(DateTime.fromISO(r.due_iso, { zone: cfg.tz }) - when.due) < 90000)) {
    out.reply = `You already have that reminder, ${describe(when.due, when.repeat)}.`;
  } else {
    out.add.push({ text: task, due_at: when.due.startOf('second').toISO({ suppressMilliseconds: true }), repeat_minutes: when.repeat });
    const what = task === 'Reminder' ? '' : ` to ${toYou(lowerFirst(task))}`;
    if (when.repeat && when.repeat < 1440) out.reply = `Okay, ${fmtRepeat(when.repeat, when.due)} I'll remind you${what}, starting at ${fmtTime(when.due)}.`;
    else if (when.repeat) out.reply = `Okay, ${fmtRepeat(when.repeat, when.due)} I'll remind you${what}.`;
    else if (when.relative !== null && when.relative < 60) out.reply = `Okay, I'll remind you${what} in ${when.relative} minute${when.relative === 1 ? '' : 's'}.`;
    else out.reply = `Okay, I'll remind you${what} ${describe(when.due, null)}.`;
    out.emotion = 'happy';
  }
} else if (isList) {
  out.reply = !pendingCount ? 'You have no reminders.'
    : `You have ${pendingCount} reminder${pendingCount > 1 ? 's' : ''}: ${remindersSpoken()}.`;
} else if (isWaterAsk) {
  const g = Number(ctx.water_today ?? 0);
  out.reply = g ? `You've logged ${g} glass${g > 1 ? 'es' : ''} of water today.`
    : "You haven't logged any water today. Tap the button when the water reminder shows.";
} else if (isWaterLog) {
  const g = Number(ctx.water_today ?? 0) + 1;
  out.events.push({ type: 'water_ack', source: 'voice' });
  out.reply = `Nice. That's ${g} glass${g > 1 ? 'es' : ''} of water today.`;
  out.emotion = 'happy';
} else if (isTime) {
  out.reply = `It's ${now.toFormat('h:mm a')}.`;
} else if (isDate) {
  out.reply = `It's ${now.toFormat('cccc, d LLLL')}.`;
} else {
  // ---------------------------------------------------------------- everything else: ask the LLM
  const wmo = c => c === 0 ? 'clear' : c <= 3 ? 'partly cloudy' : (c === 45 || c === 48) ? 'foggy'
    : (c >= 51 && c <= 67) ? 'rainy' : (c >= 71 && c <= 77) ? 'snowy' : (c >= 80 && c <= 82) ? 'showers' : c >= 95 ? 'thunderstorms' : 'mixed';
  let weather = 'unavailable';
  if (wx.current) {
    const c = wx.current, d = wx.daily || {};
    weather = `now ${Math.round(c.temperature_2m)} C (feels ${Math.round(c.apparent_temperature)} C), ` +
      `${wmo(c.weather_code)}, humidity ${c.relative_humidity_2m}%, wind ${Math.round(c.wind_speed_10m)} km/h.`;
    if (d.time) {
      const names = ['Today', 'Tomorrow', 'The day after'];
      weather += ' ' + d.time.slice(0, 3).map((t, i) =>
        `${names[i]} (${t}): ${Math.round(d.temperature_2m_min[i])} to ${Math.round(d.temperature_2m_max[i])} C, ` +
        `${wmo(d.weather_code[i])}, ${d.precipitation_probability_max[i]}% chance of rain`).join('. ') + '.';
    }
  }
  const system = `You are ${cfg.assistantName}, a friendly voice assistant on ${cfg.userName}'s desk, inside a tiny device with a speaker.
Your answer is spoken aloud. Answer in 1 to 3 short sentences of plain words. No markdown, no lists, no emojis, no URLs. Do not ask follow-up questions.

Facts you may use (do not invent others):
- Local time: ${now.toFormat('cccc d LLLL yyyy, h:mm a')}, timezone ${cfg.tz}.
- Location: ${cfg.city}.
- Weather: ${weather}
- Glasses of water logged today: ${ctx.water_today ?? 0}.
- Pending reminders: ${pendingCount ? remindersSpoken() : 'none'}.

You cannot set, change or cancel reminders in this answer. If the user wants that, tell them to say it like: remind me to call the bank at 5 pm.
If the user's words make no sense, ask them to say it again.`;
  out.mode = 'llm';
  out.llmBody = {
    model: cfg.llmModel,
    temperature: 0.3,
    stream: false,
    messages: [{ role: 'system', content: system },
               ...(ctx.history || []).map(h => ({ role: h.role, content: h.content })),
               { role: 'user', content: transcript }],
  };
}

return [{ json: out }];
