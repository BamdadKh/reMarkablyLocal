// Reads a calendar from an ICS address or a CalDAV collection, and turns it into the events the tablet
// asks for. The tablet only takes single events, so repeating ones are written out here.

export interface CalendarSource {
  provider: 'ics' | 'caldav';
  /** An iCalendar file (https or webcal), or the address of one CalDAV calendar. */
  url: string;
  user?: string;
  password?: string;
}

/** As the tablet reads it. Times are ISO 8601; one without "Z" is taken as the tablet's own time. */
export interface CalendarEvent {
  id: string;
  seriesId?: string;
  title: string;
  description: string;
  locations: string[];
  startTime: string;
  endTime: string;
  responseStatus?: 'accepted' | 'tentative' | 'declined';
  attendees: { email: string }[];
  organizer?: { email: string };
}

const DAY = 86_400_000;
const MAX_BYTES = 10 * 1024 * 1024;
const MAX_EVENTS = 500;

// ---- the file format ----

interface Property { name: string; params: Record<string, string>; value: string }
interface Component { name: string; properties: Property[]; children: Component[] }

export function parseIcs(text: string): Component {
  const root: Component = { name: '', properties: [], children: [] };
  const open = [root];
  for (const line of text.replace(/\r?\n[ \t]/g, '').split(/\r?\n/)) {
    const match = /^([A-Za-z0-9-]+)((?:;[A-Za-z0-9-]+=(?:"[^"]*"|[^";:])*)*):(.*)$/.exec(line);
    if (!match) continue;
    const name = match[1].toUpperCase();
    const params: Record<string, string> = {};
    for (const [, key, value] of match[2].matchAll(/;([A-Za-z0-9-]+)=((?:"[^"]*"|[^";:])*)/g))
      params[key.toUpperCase()] = value.replaceAll('"', '');
    const here = open[open.length - 1];
    if (name === 'BEGIN') {
      const child = { name: match[3].toUpperCase(), properties: [], children: [] };
      here.children.push(child);
      open.push(child);
    } else if (name === 'END') {
      if (open.length > 1) open.pop();
    } else {
      here.properties.push({ name, params, value: match[3] });
    }
  }
  return root;
}

const find = (component: Component, name: string) => component.properties.find((p) => p.name === name);
const all = (component: Component, name: string) => component.properties.filter((p) => p.name === name);
const unescape = (text: string) => text.replace(/\\([\\;,nN])/g, (_, c) => c === 'n' || c === 'N' ? '\n' : c);
const textOf = (component: Component, name: string) => unescape(find(component, name)?.value ?? '');

// ---- times ----

/** A clock reading (held as if it were UTC) and where the clock is: 'utc', 'local' or a zone name. */
interface Time { wall: number; zone: string; date: boolean }

function parseTime(value: string, params: Record<string, string> = {}): Time | null {
  const match = /^(\d{4})(\d\d)(\d\d)(?:T(\d\d)(\d\d)(\d\d)(Z)?)?$/.exec(value.trim());
  if (!match) return null;
  const [, y, m, d, H = '0', M = '0', S = '0', z] = match;
  const date = match[4] === undefined;
  const at = new Date(Date.UTC(2000, +m - 1, +d, +H, +M, +S));
  at.setUTCFullYear(+y);
  return { wall: at.getTime(), zone: z ? 'utc' : date ? 'local' : params.TZID || 'local', date };
}

const formats = new Map<string, Intl.DateTimeFormat | null>();
function formatFor(zone: string) {
  if (!formats.has(zone)) {
    try {
      formats.set(zone, new Intl.DateTimeFormat('en-US', { timeZone: zone, hourCycle: 'h23',
        year: 'numeric', month: 'numeric', day: 'numeric', hour: 'numeric', minute: 'numeric', second: 'numeric' }));
    } catch {
      formats.set(zone, null); // not a name this machine knows, e.g. Outlook's "W. Europe Standard Time"
    }
  }
  return formats.get(zone);
}

/** How far a known zone's clock is ahead of UTC at an instant. */
function ahead(format: Intl.DateTimeFormat, instant: number) {
  const parts = Object.fromEntries(format.formatToParts(instant).map((p) => [p.type, Number(p.value)]));
  return Date.UTC(parts.year, parts.month - 1, parts.day, parts.hour, parts.minute, parts.second)
    - Math.floor(instant / 1000) * 1000;
}

const offsetOf = (text: string) => {
  const match = /^([+-])(\d\d)(\d\d)/.exec(text);
  return match ? (match[1] === '-' ? -1 : 1) * (+match[2] * 60 + +match[3]) * 60_000 : 0;
};

/** The offset a VTIMEZONE block in the file gives for a clock reading: its latest change before it. */
function offsetFromFile(zone: Component, wall: number) {
  let latest = -Infinity;
  let offset = 0;
  for (const part of zone.children) {
    const start = parseTime(find(part, 'DTSTART')?.value ?? '');
    if (!start) continue;
    const rule = find(part, 'RRULE')?.value;
    const until = parseTime(/UNTIL=([0-9TZ]+)/.exec(rule ?? '')?.[1] ?? '')?.wall ?? Infinity;
    for (const onset of rule ? repeats(start.wall, rule) : [start.wall]) {
      if (onset > wall || onset > until) break;
      if (onset > latest) { latest = onset; offset = offsetOf(find(part, 'TZOFFSETTO')?.value ?? ''); }
    }
  }
  return offset;
}

type Zones = Map<string, Component>;

/** The moment a time means. A "local" time has none, and is compared as if it were UTC. */
function instant(time: Time, zones: Zones) {
  if (time.zone === 'utc' || time.zone === 'local') return time.wall;
  const format = formatFor(time.zone);
  if (format) return time.wall - ahead(format, time.wall - ahead(format, time.wall));
  const zone = zones.get(time.zone);
  return zone ? time.wall - offsetFromFile(zone, time.wall) : time.wall;
}

function iso(at: number, local: boolean) {
  const text = new Date(at).toISOString();
  return local ? text.slice(0, 19) : text.replace('.000Z', 'Z');
}

// ---- repetition ----

const WEEKDAYS = ['SU', 'MO', 'TU', 'WE', 'TH', 'FR', 'SA'];
const UNSUPPORTED = ['BYWEEKNO', 'BYYEARDAY', 'BYHOUR', 'BYMINUTE', 'BYSECOND'];

/**
 * The clock readings a rule gives, in order and starting with the first event. COUNT is applied here;
 * UNTIL is left to the caller, who knows the zone. A rule we cannot follow gives only the first.
 */
export function* repeats(start: number, rule: string): Generator<number> {
  const parts = Object.fromEntries(rule.split(';').map((part) => part.toUpperCase().split('=')));
  yield start;
  const list = (name: string) => parts[name] ? String(parts[name]).split(',') : [];
  const numbers = (name: string) => list(name).map(Number).filter(Number.isInteger);
  const byMonth = numbers('BYMONTH');
  const byMonthDay = numbers('BYMONTHDAY');
  const bySetPos = numbers('BYSETPOS');
  const byDay = list('BYDAY').flatMap((text) => {
    const match = /^([+-]?\d+)?(SU|MO|TU|WE|TH|FR|SA)$/.exec(text);
    return match ? [{ nth: Number(match[1] ?? 0), weekday: WEEKDAYS.indexOf(match[2]) }] : [];
  });
  const frequency = parts.FREQ;
  const interval = Math.max(Number(parts.INTERVAL) || 1, 1);
  const count = Number(parts.COUNT) || Infinity;
  if (!['DAILY', 'WEEKLY', 'MONTHLY', 'YEARLY'].includes(frequency) || UNSUPPORTED.some((name) => parts[name])
    || (frequency === 'YEARLY' && byDay.length && !byMonth.length)) return;

  const first = new Date(start);
  const time = ((start % DAY) + DAY) % DAY;
  const day = (year: number, month: number, date: number) => {
    const at = new Date(Date.UTC(2000, month, date));
    at.setUTCFullYear(year + Math.floor(month / 12), ((month % 12) + 12) % 12, date);
    return at.getTime();
  };
  const weekStart = Math.max(WEEKDAYS.indexOf(parts.WKST ?? 'MO'), 0);
  const monthOk = (at: number) => !byMonth.length || byMonth.includes(new Date(at).getUTCMonth() + 1);

  /** The days a rule picks in one month. */
  const inMonth = (year: number, month: number) => {
    const length = new Date(day(year, month + 1, 0)).getUTCDate();
    const weekday = (date: number) => new Date(day(year, month, date)).getUTCDay();
    const onDay = (date: number) => !byDay.length || byDay.some(({ nth, weekday: wanted }) =>
      wanted === weekday(date) && (!nth
        || nth === Math.floor((date - 1) / 7) + 1 || nth === -(Math.floor((length - date) / 7) + 1)));
    let dates: number[];
    if (byMonthDay.length) dates = byMonthDay.map((d) => d < 0 ? length + d + 1 : d);
    else if (byDay.length) dates = Array.from({ length }, (_, i) => i + 1);
    else dates = [first.getUTCDate()];
    return dates.filter((d) => d >= 1 && d <= length && onDay(d)).map((d) => day(year, month, d));
  };

  const year = first.getUTCFullYear();
  const month = first.getUTCMonth();
  const midnight = start - time;
  let found = 1;
  // bounded, so that a rule that never matches cannot run for ever
  for (let n = 0; n < 200_000 && found < count; n++) {
    const step = n * interval;
    let days: number[];
    if (frequency === 'DAILY') {
      const at = midnight + step * DAY;
      const date = new Date(at);
      const length = new Date(day(date.getUTCFullYear(), date.getUTCMonth() + 1, 0)).getUTCDate();
      days = monthOk(at)
        && (!byMonthDay.length || byMonthDay.some((d) => (d < 0 ? length + d + 1 : d) === date.getUTCDate()))
        && (!byDay.length || byDay.some((d) => d.weekday === date.getUTCDay())) ? [at] : [];
    } else if (frequency === 'WEEKLY') {
      const week = midnight - ((first.getUTCDay() - weekStart + 7) % 7) * DAY + step * 7 * DAY;
      const wanted = byDay.length ? byDay.map((d) => d.weekday) : [first.getUTCDay()];
      days = wanted.map((w) => week + ((w - weekStart + 7) % 7) * DAY).filter(monthOk);
    } else if (frequency === 'MONTHLY') {
      const at = day(year, month + step, 1);
      days = monthOk(at) ? inMonth(new Date(at).getUTCFullYear(), new Date(at).getUTCMonth()) : [];
    } else {
      days = (byMonth.length ? byMonth : [month + 1]).flatMap((m) => inMonth(year + step, m - 1));
    }
    if (days[0] !== undefined && days[0] > day(9999, 0, 1)) return;
    days = [...new Set(days)].sort((a, b) => a - b);
    if (bySetPos.length)
      days = [...new Set(bySetPos.map((p) => days.at(p > 0 ? p - 1 : p)).filter((d) => d !== undefined))]
        .sort((a, b) => a - b);
    for (const at of days) {
      if (at + time <= start || found >= count) continue;
      found++;
      yield at + time;
    }
  }
}

// ---- events ----

const emailOf = (property: Property) =>
  /^mailto:(.+)$/i.exec(property.params.EMAIL ? `mailto:${property.params.EMAIL}` : property.value)?.[1] ?? '';

function lengthOf(event: Component, start: Time, zones: Zones) {
  const end = find(event, 'DTEND');
  const until = end && parseTime(end.value, end.params);
  if (until) return Math.max(instant(until, zones) - instant(start, zones), 0);
  const duration = /^\+?P(?:(\d+)W)?(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?(?:(\d+)S)?)?$/
    .exec(find(event, 'DURATION')?.value ?? '');
  if (!duration) return start.date ? DAY : 0;
  const [w, d, h, m, s] = duration.slice(1).map((n) => Number(n ?? 0));
  return (w * 7 + d) * DAY + ((h * 60 + m) * 60 + s) * 1000;
}

function reply(event: Component, start: Time, at: number, length: number, mine: string[]) {
  const people = all(event, 'ATTENDEE');
  const me = people.find((p) => mine.includes(emailOf(p).toLowerCase()));
  const answer = me?.params.PARTSTAT?.toLowerCase();
  const local = start.zone === 'local';
  const location = textOf(event, 'LOCATION');
  const organizer = find(event, 'ORGANIZER');
  const result: Omit<CalendarEvent, 'id'> = {
    title: textOf(event, 'SUMMARY'),
    description: textOf(event, 'DESCRIPTION'),
    locations: location ? [location] : [],
    startTime: iso(at, local),
    endTime: iso(at + length, local),
    attendees: people.map(emailOf).filter(Boolean).slice(0, 200).map((email) => ({ email })),
  };
  if (answer === 'accepted' || answer === 'tentative' || answer === 'declined') result.responseStatus = answer;
  if (organizer && emailOf(organizer)) result.organizer = { email: emailOf(organizer) };
  return result;
}

const cancelled = (event: Component) => find(event, 'STATUS')?.value.toUpperCase() === 'CANCELLED';

/**
 * The events of one or more iCalendar files that touch the time between `from` and `to`.
 * `mine` are the owner's addresses (lower case), to tell how they answered an invitation.
 */
export function eventsBetween(files: string[], from: number, to: number, mine: string[],
  makeId: (text: string) => string): CalendarEvent[] {
  const out: CalendarEvent[] = [];
  for (const file of files) {
    const calendars = parseIcs(file).children.filter((c) => c.name === 'VCALENDAR');
    for (const calendar of calendars) {
      const zones: Zones = new Map(calendar.children.filter((c) => c.name === 'VTIMEZONE')
        .map((zone) => [find(zone, 'TZID')?.value ?? '', zone]));
      const events = calendar.children.filter((c) => c.name === 'VEVENT');
      const moment = (p: Property, value = p.value) => {
        const time = parseTime(value, p.params);
        return time && instant(time, zones);
      };
      // occurrences that were moved or cancelled on their own, by the time they would have had
      const changed = new Set(events.flatMap((event) => {
        const id = find(event, 'RECURRENCE-ID');
        return id ? [`${textOf(event, 'UID')} ${moment(id)}`] : [];
      }));

      for (const event of events) {
        const property = find(event, 'DTSTART');
        const start = property && parseTime(property.value, property.params);
        const uid = textOf(event, 'UID');
        if (!start || !uid || cancelled(event)) continue;
        const length = lengthOf(event, start, zones);
        const override = find(event, 'RECURRENCE-ID');
        const rule = find(event, 'RRULE')?.value;
        const add = (at: number, key: string, series: boolean) => {
          if (at >= to || at + Math.max(length, 1) <= from) return;
          out.push({ id: makeId(key), ...(series ? { seriesId: makeId(uid) } : {}),
            ...reply(event, start, at, length, mine) });
        };

        if (override) {
          add(instant(start, zones), `${uid} ${moment(override)}`, true);
          continue;
        }
        const skipped = new Set(all(event, 'EXDATE').flatMap((p) => p.value.split(',').map((v) => moment(p, v))));
        const extra = all(event, 'RDATE').flatMap((p) => p.value.split(',').map((v) => moment(p, v)));
        const series = Boolean(rule || extra.length);
        const one = (at: number) => {
          if (!skipped.has(at) && !changed.has(`${uid} ${at}`)) add(at, series ? `${uid} ${at}` : uid, series);
          skipped.add(at); // an extra date that the rule also gives is one event
        };
        const limit = parseTime(/UNTIL=([0-9TZ]+)/i.exec(rule ?? '')?.[1] ?? '');
        // UNTIL is in UTC when the event has a zone; a bare date includes that whole day
        const until = !limit ? Infinity : limit.date ? limit.wall + DAY - 1 : limit.wall;
        for (const wall of rule ? repeats(start.wall, rule) : [start.wall]) {
          const at = instant({ ...start, wall }, zones);
          if (at > until || at >= to) break;
          one(at);
        }
        for (const at of extra) if (at !== null) one(at);
      }
    }
  }
  return out.sort((a, b) => Date.parse(a.startTime) - Date.parse(b.startTime)).slice(0, MAX_EVENTS);
}

// ---- fetching ----

const entities: Record<string, string> = { amp: '&', lt: '<', gt: '>', quot: '"', apos: "'" };

/** The calendar files inside a CalDAV reply. */
export function calendarData(xml: string) {
  const blocks = xml.matchAll(/<(?:[\w-]+:)?calendar-data(?:\s[^>]*)?>([\s\S]*?)<\/(?:[\w-]+:)?calendar-data>/g);
  return [...blocks].map(([, body]) => body.replace(/<!\[CDATA\[([\s\S]*?)\]\]>|&(#x?[0-9a-fA-F]+|\w+);/g,
    (whole, data, entity) => {
      if (data !== undefined) return data;
      if (entity[0] !== '#') return entities[entity] ?? whole;
      const code = entity[1] === 'x' ? parseInt(entity.slice(2), 16) : Number(entity.slice(1));
      return code <= 0x10ffff ? String.fromCodePoint(code) : whole;
    }));
}

async function textFrom(res: Response) {
  const chunks: Uint8Array[] = [];
  let size = 0;
  for await (const chunk of res.body ?? []) {
    size += chunk.length;
    if (size > MAX_BYTES) throw new Error('the calendar is too large');
    chunks.push(chunk);
  }
  return Buffer.concat(chunks).toString('utf8');
}

/** The calendar's files. Errors never repeat the address, which may itself be a secret. */
export async function fetchCalendar(source: CalendarSource, from: number, to: number) {
  const headers: Record<string, string> = {};
  if (source.user) headers.Authorization =
    `Basic ${Buffer.from(`${source.user}:${source.password ?? ''}`).toString('base64')}`;
  const stamp = (at: number) => iso(at - (at % 1000), false).replace(/[-:]/g, '');
  const caldav = source.provider === 'caldav';
  const res = await fetch(source.url.replace(/^webcals?:/i, 'https:'), {
    method: caldav ? 'REPORT' : 'GET',
    headers: caldav ? { ...headers, Depth: '1', 'Content-Type': 'application/xml; charset=utf-8' } : headers,
    body: caldav ? '<?xml version="1.0" encoding="utf-8"?>'
      + '<c:calendar-query xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav">'
      + '<d:prop><c:calendar-data/></d:prop><c:filter><c:comp-filter name="VCALENDAR">'
      + `<c:comp-filter name="VEVENT"><c:time-range start="${stamp(from)}" end="${stamp(to)}"/>`
      + '</c:comp-filter></c:comp-filter></c:filter></c:calendar-query>' : undefined,
    signal: AbortSignal.timeout(20_000),
  });
  if (!res.ok) {
    await res.body?.cancel();
    throw new Error(`the calendar server answered ${res.status}`);
  }
  const text = await textFrom(res);
  if (caldav) return calendarData(text);
  if (!text.includes('BEGIN:VCALENDAR')) throw new Error('that address is not a calendar file');
  return [text];
}
