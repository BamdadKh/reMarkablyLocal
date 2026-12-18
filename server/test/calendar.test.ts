import assert from 'node:assert/strict';
import { describe, test } from 'node:test';
import { calendarData, eventsBetween, repeats } from '../src/calendar.ts';

const at = (text: string) => Date.parse(text);
const file = (...events: string[]) => ['BEGIN:VCALENDAR', ...events, 'END:VCALENDAR'].join('\r\n');
const event = (...lines: string[]) => ['BEGIN:VEVENT', ...lines, 'END:VEVENT'].join('\r\n');
const between = (text: string, from: string, to: string, mine: string[] = []) =>
  eventsBetween([text], at(from), at(to), mine, (key) => key);
const starts = (list: { startTime: string }[]) => list.map((e) => e.startTime);

/** The days a rule gives from 1 December 2026, a Tuesday. */
const days = (rule: string, take = 4) => {
  const out: string[] = [];
  for (const wall of repeats(at('2026-12-01T09:00:00Z'), rule)) {
    out.push(new Date(wall).toISOString().slice(0, 10));
    if (out.length === take) break;
  }
  return out;
};

describe('repeating rules', () => {
  test('by day, week, month and year', () => {
    assert.deepEqual(days('FREQ=DAILY;INTERVAL=3'), ['2026-12-01', '2026-12-04', '2026-12-07', '2026-12-10']);
    assert.deepEqual(days('FREQ=WEEKLY;BYDAY=TU,TH'), ['2026-12-01', '2026-12-03', '2026-12-08', '2026-12-10']);
    assert.deepEqual(days('FREQ=WEEKLY;INTERVAL=2'), ['2026-12-01', '2026-12-15', '2026-12-29', '2027-01-12']);
    assert.deepEqual(days('FREQ=MONTHLY'), ['2026-12-01', '2027-01-01', '2027-02-01', '2027-03-01']);
    assert.deepEqual(days('FREQ=MONTHLY;BYDAY=-1FR', 3), ['2026-12-01', '2026-12-25', '2027-01-29']);
    assert.deepEqual(days('FREQ=MONTHLY;BYMONTHDAY=31', 3), ['2026-12-01', '2026-12-31', '2027-01-31']);
    assert.deepEqual(days('FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1', 3),
      ['2026-12-01', '2026-12-31', '2027-01-29']);
    assert.deepEqual(days('FREQ=YEARLY;BYMONTH=3;BYDAY=2SU', 3), ['2026-12-01', '2027-03-14', '2028-03-12']);
  });

  test('a count includes the first; a rule that cannot be followed gives only that', () => {
    assert.deepEqual(days('FREQ=DAILY;COUNT=2'), ['2026-12-01', '2026-12-02']);
    assert.deepEqual(days('FREQ=YEARLY;BYWEEKNO=2'), ['2026-12-01']);
    assert.deepEqual(days('FREQ=MINUTELY'), ['2026-12-01']);
  });
});

describe('events', () => {
  test('the fields the tablet reads', () => {
    const [meeting] = between(file(event(
      'UID:a', 'DTSTART:20261218T090000Z', 'DTEND:20261218T093000Z',
      'SUMMARY:Planning\\, part 2', 'DESCRIPTION:Line one\\nline ', ' two', 'LOCATION:Room 4',
      'ORGANIZER;CN="Ann: lead":mailto:ann@example.com',
      'ATTENDEE;PARTSTAT=TENTATIVE:MAILTO:Me@example.com',
      'ATTENDEE;PARTSTAT=DECLINED:mailto:bo@example.com',
    )), '2026-12-18T00:00:00Z', '2026-12-19T00:00:00Z', ['me@example.com']);
    assert.deepEqual(meeting, {
      id: 'a', title: 'Planning, part 2', description: 'Line one\nline two', locations: ['Room 4'],
      startTime: '2026-12-18T09:00:00Z', endTime: '2026-12-18T09:30:00Z', responseStatus: 'tentative',
      attendees: [{ email: 'Me@example.com' }, { email: 'bo@example.com' }],
      organizer: { email: 'ann@example.com' },
    });
  });

  test('a weekly meeting keeps its hour across a clock change, with one moved and one dropped', () => {
    const list = between(file(
      event('UID:w', 'DTSTART;TZID=Europe/Berlin:20261012T100000', 'DURATION:PT1H', 'SUMMARY:Stand-up',
        'RRULE:FREQ=WEEKLY;UNTIL=20261109T090000Z', 'EXDATE;TZID=Europe/Berlin:20261019T100000'),
      event('UID:w', 'RECURRENCE-ID;TZID=Europe/Berlin:20261102T100000', 'SUMMARY:Stand-up, later',
        'DTSTART;TZID=Europe/Berlin:20261102T140000', 'DTEND;TZID=Europe/Berlin:20261102T150000'),
    ), '2026-10-01T00:00:00Z', '2026-12-01T00:00:00Z');
    assert.deepEqual(starts(list), ['2026-10-12T08:00:00Z', '2026-10-26T09:00:00Z',
      '2026-11-02T13:00:00Z', '2026-11-09T09:00:00Z']);
    assert.equal(list[2].title, 'Stand-up, later');
    assert.equal(list[1].endTime, '2026-10-26T10:00:00Z');
    assert.deepEqual([...new Set(list.map((e) => e.seriesId))], ['w']);
    assert.equal(new Set(list.map((e) => e.id)).size, 4);
  });

  test('a zone only the file names is worked out from the file', () => {
    const zone = ['BEGIN:VTIMEZONE', 'TZID:W. Europe Standard Time',
      'BEGIN:STANDARD', 'DTSTART:16010101T030000', 'TZOFFSETFROM:+0200', 'TZOFFSETTO:+0100',
      'RRULE:FREQ=YEARLY;BYDAY=-1SU;BYMONTH=10', 'END:STANDARD',
      'BEGIN:DAYLIGHT', 'DTSTART:16010101T020000', 'TZOFFSETFROM:+0100', 'TZOFFSETTO:+0200',
      'RRULE:FREQ=YEARLY;BYDAY=-1SU;BYMONTH=3', 'END:DAYLIGHT', 'END:VTIMEZONE'].join('\r\n');
    const list = between(file(zone,
      event('UID:s', 'DTSTART;TZID="W. Europe Standard Time":20260701T120000'),
      event('UID:t', 'DTSTART;TZID="W. Europe Standard Time":20261201T120000'),
    ), '2026-01-01T00:00:00Z', '2027-01-01T00:00:00Z');
    assert.deepEqual(starts(list), ['2026-07-01T10:00:00Z', '2026-12-01T11:00:00Z']);
  });

  test('all-day and floating times are left for the tablet to place', () => {
    const list = between(file(
      event('UID:d', 'DTSTART;VALUE=DATE:20261224'),
      event('UID:f', 'DTSTART:20261224T180000', 'DTEND:20261224T190000'),
    ), '2026-12-20T00:00:00Z', '2026-12-30T00:00:00Z');
    assert.deepEqual(list.map((e) => [e.startTime, e.endTime]), [
      ['2026-12-24T00:00:00', '2026-12-25T00:00:00'], ['2026-12-24T18:00:00', '2026-12-24T19:00:00']]);
  });

  test('only what touches the window, and nothing cancelled or without an id', () => {
    const list = between(file(
      event('UID:running', 'DTSTART:20261217T230000Z', 'DTEND:20261218T010000Z'),
      event('UID:past', 'DTSTART:20261217T100000Z', 'DTEND:20261217T110000Z'),
      event('UID:later', 'DTSTART:20261219T000000Z'),
      event('UID:off', 'DTSTART:20261218T100000Z', 'STATUS:CANCELLED'),
      event('DTSTART:20261218T100000Z'),
      event('UID:old', 'DTSTART:20200101T100000Z', 'RRULE:FREQ=DAILY'),
    ), '2026-12-18T00:00:00Z', '2026-12-19T00:00:00Z');
    assert.deepEqual(list.map((e) => e.id), ['running', 'old 1797588000000']);
  });
});

test('the calendar files in a CalDAV reply', () => {
  const xml = '<d:multistatus xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav">'
    + '<d:response><c:calendar-data>BEGIN:VCALENDAR&#13;\nX:a &amp;lt; &lt;b&gt;\nEND:VCALENDAR</c:calendar-data></d:response>'
    + '<d:response><c:calendar-data><![CDATA[BEGIN:VCALENDAR\nY:&amp;\nEND:VCALENDAR]]></c:calendar-data></d:response>'
    + '</d:multistatus>';
  assert.deepEqual(calendarData(xml), [
    'BEGIN:VCALENDAR\r\nX:a &lt; <b>\nEND:VCALENDAR', 'BEGIN:VCALENDAR\nY:&amp;\nEND:VCALENDAR']);
});
