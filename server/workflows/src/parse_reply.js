// "Parse reply" node of the DeskBuddy voice workflow (copied into the workflow by build.py).
// Picks the sentence to speak (from the rules in "Understand", or from the LLM)
// and packs everything that must be saved into one base64 parameter for SQL.
const u = $('Understand').first().json;

let reply = u.reply;
if (u.mode === 'llm') {
  const answered = Array.isArray($json.choices);
  let raw = String($json.choices?.[0]?.message?.content ?? '');
  raw = raw.replace(/<think>[\s\S]*?<\/think>/gi, ' ');   // reasoning models
  reply = raw.replace(/[*_#`>~]/g, '').replace(/\s+/g, ' ').trim().slice(0, 400);
  if (!reply) reply = answered ? "Sorry, I didn't catch that." : "I can't reach my language model right now. Reminders still work.";
}

const turns = [];
if (u.transcript) turns.push({ role: 'user', content: u.transcript });
turns.push({ role: 'assistant', content: reply });

const s = JSON.stringify({
  add: u.add || [], cancel: u.cancel || [], cancel_all: !!u.cancelAll, events: u.events || [], turns,
});
// base64 keeps the whole payload in ONE SQL parameter (no comma-splitting issues)
const b64 = typeof Buffer !== 'undefined' ? Buffer.from(s, 'utf8').toString('base64')
  : btoa(unescape(encodeURIComponent(s)));

return [{ json: { reply, emotion: u.emotion === 'happy' ? 'happy' : 'neutral', mode: u.mode, payload_b64: b64 } }];
