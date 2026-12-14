-- Runs once, on the first start of the postgres container.
CREATE DATABASE deskbuddy;
\connect deskbuddy

CREATE TABLE reminders (
  id             serial PRIMARY KEY,
  text           text        NOT NULL,
  due_at         timestamptz NOT NULL,
  repeat_minutes integer     CHECK (repeat_minutes IS NULL OR repeat_minutes > 0),
  done           boolean     NOT NULL DEFAULT false,
  created_at     timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX reminders_due_idx ON reminders (done, due_at);

-- short rolling memory of the conversation (last few turns go into each prompt)
CREATE TABLE conversation (
  id         bigserial PRIMARY KEY,
  role       text NOT NULL CHECK (role IN ('user', 'assistant')),
  content    text NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now()
);

-- events from the device (water_ack, reminder_ack)
CREATE TABLE events (
  id         bigserial PRIMARY KEY,
  type       text  NOT NULL,
  payload    jsonb NOT NULL DEFAULT '{}'::jsonb,
  created_at timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX events_type_time_idx ON events (type, created_at);
