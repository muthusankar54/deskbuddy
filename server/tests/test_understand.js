// Tests for the rules in server/workflows/src/understand.js (the "Understand" node).
//   node server/tests/test_understand.js
// Needs luxon (n8n ships it). Set LUXON=/path/to/node_modules/luxon if it is not found.
const fs = require('fs');
const path = require('path');

let luxon;
for (const p of [process.env.LUXON, 'luxon', path.join(__dirname, '../../.tools/n8n/node_modules/luxon')]) {
  if (!p) continue;
  try { luxon = require(p); break; } catch (e) { /* try the next place */ }
}
if (!luxon) { console.error('luxon not found: npm install luxon, or set LUXON=...'); process.exit(2); }
const { DateTime, Settings } = luxon;

const code = fs.readFileSync(path.join(__dirname, '../workflows/src/understand.js'), 'utf8');
const node = new Function('$', 'DateTime', code);
const TZ = 'Asia/Kolkata';

function understand(text, { now = '2026-12-13T20:10:30', reminders = [], water = 0 } = {}) {
  Settings.now = () => Date.now();
  const fixed = DateTime.fromISO(now, { zone: TZ }).toMillis();
  Settings.now = () => fixed;
  const data = {
    Config: { assistantName: 'Buddy', userName: 'Alice', city: 'Mumbai', tz: TZ, wakeHour: 7, sleepHour: 23, llmModel: 'test' },
    'Speech to text': { text },
    'Load context': { reminders, reminder_count: reminders.length, history: [], water_today: water },
    Weather: { current: { temperature_2m: 24.2, apparent_temperature: 25, weather_code: 2, relative_humidity_2m: 60, wind_speed_10m: 9 } },
  };
  return node(name => ({ first: () => ({ json: data[name] }) }), DateTime)[0].json;
}

let failed = 0, total = 0;
function check(label, ok, detail) {
  total++;
  if (!ok) { failed++; console.log(`FAIL ${label}\n     ${detail}`); }
}
const local = iso => DateTime.fromISO(iso, { zone: TZ }).toFormat('yyyy-MM-dd HH:mm');

// ---- adding reminders.  now = Sunday 13 Dec 2026, 20:10 unless given.  [said, due, repeat, task, reply, now]
const SUN_8PM = undefined, MON_10AM = '2026-12-14T10:00:00', MON_6AM = '2026-12-14T06:00:00';
const adds = [
  ['Remind me to call the bank at 5 p.m.', '2026-12-14 17:00', null, 'Call the bank', "Okay, I'll remind you to call the bank at 5 PM tomorrow."],
  ['Remind me to check the oven in two minutes.', '2026-12-13 20:12', null, 'Check the oven', "Okay, I'll remind you to check the oven in 2 minutes."],
  ['Every day at 9 a.m. remind me to stretch', '2026-12-14 09:00', 1440, 'Stretch', "Okay, every day at 9 AM I'll remind you to stretch."],
  ['Every day at 9 remind me to stretch', '2026-12-14 09:00', 1440, 'Stretch'],
  ['Every day at 6 remind me to go for a walk', '2026-12-14 18:00', 1440, 'Go for a walk'],
  ['Remind me to call Amma at 6 PM', '2026-12-14 18:00', null, 'Call Amma', "Okay, I'll remind you to call Amma at 6 PM.", MON_10AM],
  ['remind me at 5 to take my medicine', '2026-12-14 17:00', null, 'Take my medicine', "Okay, I'll remind you to take your medicine at 5 PM tomorrow."],
  ['remind me at 9 to drink milk', '2026-12-13 21:00', null, 'Drink milk', "Okay, I'll remind you to drink milk at 9 PM."],
  ['Remind me at 7 to leave for office', '2026-12-14 07:00', null, 'Leave for office', null, MON_6AM],
  ['Remind me tomorrow at 7:30 am to go for a walk', '2026-12-14 07:30', null, 'Go for a walk', "Okay, I'll remind you to go for a walk at 7:30 AM tomorrow."],
  ['Remind me tomorrow at 9 to call the plumber', '2026-12-14 09:00', null, 'Call the plumber'],
  ['Remind me tomorrow to pay the rent', '2026-12-14 09:00', null, 'Pay the rent'],
  ['Remind me to stand up every 30 minutes', '2026-12-13 20:40', 30, 'Stand up', "Okay, every 30 minutes I'll remind you to stand up, starting at 8:40 PM."],
  ['Remind me every hour to check my posture', '2026-12-13 21:10', 60, 'Check my posture'],
  ['Remind me every two hours to drink water', '2026-12-13 22:10', 120, 'Drink water'],
  ['Set a reminder for 5:30 pm to pick up the kids', '2026-12-14 17:30', null, 'Pick up the kids'],
  ['Remind me in half an hour to turn off the stove', '2026-12-13 20:40', null, 'Turn off the stove'],
  ['Remind me in an hour and a half to call back', '2026-12-13 21:40', null, 'Call back'],
  ['Remind me in 2 hours to take the clothes in', '2026-12-13 22:10', null, 'Take the clothes in'],
  ['Wake me up at 6 am', '2026-12-14 06:00', null, 'Wake up'],
  ['Remind me on Friday at 4 pm to submit the report', '2026-12-18 16:00', null, 'Submit the report', "Okay, I'll remind you to submit the report at 4 PM on Friday."],
  ['Remind me at noon to eat lunch', '2026-12-14 12:00', null, 'Eat lunch'],
  ['Remind me at half past six to watch the match', '2026-12-14 18:30', null, 'Watch the match', null, MON_10AM],
  ['Remind me at quarter to 9 to join the call', '2026-12-13 20:45', null, 'Join the call'],
  ['Remind me to buy 2 apples at 5 pm', '2026-12-14 17:00', null, 'Buy 2 apples'],
  ['Remind me to take two tablets at 9 pm', '2026-12-13 21:00', null, 'Take 2 tablets'],
  ['remind me tonight at 10 to lock the door', '2026-12-13 22:00', null, 'Lock the door'],
  ['Remind me every Monday at 10 am to water the plants', '2026-12-14 10:00', 10080, 'Water the plants', "Okay, every Monday at 10 AM I'll remind you to water the plants."],
  ['Remind me to call the bank at 17:00', '2026-12-14 17:00', null, 'Call the bank'],
  ['Remind me at 5.30 pm to leave', '2026-12-14 17:30', null, 'Leave'],
  ['Hey Buddy, can you remind me to send the invoice at 11 am tomorrow please', '2026-12-14 11:00', null, 'Send the invoice'],
  ['Remind me that the laundry is done in 40 minutes', '2026-12-13 20:50', null, 'The laundry is done'],
  ['Remind me the day after tomorrow at 8 pm to book tickets', '2026-12-15 20:00', null, 'Book tickets'],
  ['Remind me in the evening at 7 to call dad', '2026-12-14 19:00', null, 'Call dad'],
  ['Remind me to drink water in 5 minutes', '2026-12-13 20:15', null, 'Drink water'],
];
for (const [said, due, repeat, task, reply, now] of adds) {
  const r = understand(said, { now });
  const a = r.add[0];
  check(said, r.mode === 'direct' && r.add.length === 1 && local(a.due_at) === due && a.repeat_minutes === repeat && a.text === task &&
    (!reply || r.reply === reply) && r.cancel.length === 0,
    `got ${a ? `${local(a.due_at)} repeat=${a.repeat_minutes} task="${a.text}"` : 'no reminder'} reply="${r.reply}"\n     want ${due} repeat=${repeat} task="${task}"${reply ? ` reply="${reply}"` : ''}`);
}

// ---- no time given: ask, store nothing
for (const said of ['Remind me to call the bank', 'Set a reminder']) {
  const r = understand(said);
  check(said, r.add.length === 0 && /^When should I remind you\?/.test(r.reply), `add=${r.add.length} reply="${r.reply}"`);
}

// ---- listing, cancelling
const two = [
  { id: 1, text: 'Call the bank', due_iso: '2026-12-14T17:00:00', repeat_minutes: null },
  { id: 2, text: 'Stretch', due_iso: '2026-12-14T09:00:00', repeat_minutes: 1440 },
];
let r = understand('What reminders do I have?');
check('list none', r.reply === 'You have no reminders.' && r.mode === 'direct', r.reply);
r = understand('What reminders do I have?', { reminders: two });
check('list two', r.reply === 'You have 2 reminders: call the bank at 5 PM tomorrow, stretch every day at 9 AM.', r.reply);
r = understand('Do I have any reminders today?', { reminders: two.slice(0, 1) });
check('list one', r.reply === 'You have 1 reminder: call the bank at 5 PM tomorrow.', r.reply);
r = understand('Cancel the bank reminder', { reminders: two });
check('cancel by word', r.cancel.join() === '1' && !r.cancelAll && r.reply === 'Okay, I cancelled the reminder to call the bank.', `${r.cancel} "${r.reply}"`);
r = understand('Delete the stretch reminder please', { reminders: two });
check('cancel other', r.cancel.join() === '2', `${r.cancel} "${r.reply}"`);
r = understand('Cancel all my reminders', { reminders: two });
check('cancel all', r.cancelAll && r.reply === 'Okay, I cancelled all 2 reminders.', `${r.cancelAll} "${r.reply}"`);
r = understand('Delete the last reminder', { reminders: two });
check('cancel last', r.cancel.join() === '2', `${r.cancel}`);
r = understand('Cancel the rent reminder', { reminders: two });
check('cancel unknown', r.cancel.length === 0 && !r.cancelAll && /^I couldn't find that reminder/.test(r.reply), r.reply);
r = understand('Cancel the reminder', { reminders: two });
check('cancel which', r.cancel.length === 0 && /^Which one\?/.test(r.reply), r.reply);
r = understand('Cancel the reminder', { reminders: two.slice(0, 1) });
check('cancel the only one', r.cancel.join() === '1', `${r.cancel} "${r.reply}"`);
r = understand('Cancel the bank reminder');
check('cancel with none', r.reply === 'You have no reminders to cancel.', r.reply);
r = understand('Remind me to call the bank at 5 pm', { reminders: two });
check('no duplicate', r.add.length === 0 && /^You already have that reminder/.test(r.reply), `${r.add.length} "${r.reply}"`);

// ---- water, clock
r = understand('How much water did I drink today?', { water: 3 });
check('water 3', r.reply === "You've logged 3 glasses of water today.", r.reply);
r = understand('How many glasses of water have I had?', { water: 1 });
check('water 1', r.reply === "You've logged 1 glass of water today.", r.reply);
r = understand('How much water did I drink today?');
check('water 0', /^You haven't logged any water today/.test(r.reply), r.reply);
r = understand('I just drank a glass of water', { water: 2 });
check('water log', r.events.length === 1 && r.events[0].type === 'water_ack' && r.reply === "Nice. That's 3 glasses of water today.", `${JSON.stringify(r.events)} "${r.reply}"`);
r = understand('What time is it?');
check('time', r.reply === "It's 8:10 PM.", r.reply);
r = understand("What's the date today?");
check('date', r.reply === "It's Sunday, 13 December.", r.reply);
r = understand('');
check('silence', r.mode === 'direct' && /didn't catch/.test(r.reply), r.reply);

// ---- everything else goes to the LLM, and never changes reminders
for (const said of ['Will it rain tomorrow?', 'Tell me a joke', 'Do you remember my name?', 'Stop', 'How do I make filter coffee?']) {
  r = understand(said, { reminders: two });
  const sys = r.llmBody && r.llmBody.messages[0].content;
  check(`llm: ${said}`, r.mode === 'llm' && r.add.length === 0 && r.cancel.length === 0 && !r.cancelAll &&
    r.llmBody.messages.at(-1).content === said && /Weather: now 24 C/.test(sys) && /call the bank at 5 PM tomorrow/.test(sys),
    `mode=${r.mode} reply="${r.reply}"`);
}

console.log(`${failed ? 'FAILED' : 'ok'}: ${total} checks, ${failed} failed`);
process.exit(failed ? 1 : 0);
