"""Input checks done by the bridge before a command reaches the engine (ADR-24 item 4).

Each failure names the field and says what is expected, in words a presenter can read
off a projector. The engine still validates everything itself; these checks only make
the error arrive early and clearly.
"""
from __future__ import annotations

import datetime
import json
import re

MODES = ("current", "valid", "known", "bitemporal", "history")
_EXT = re.compile(r"^[A-Za-z0-9_.:-]{1,64}$")
_ID = re.compile(r"^[0-9]{1,20}$")
_TX = re.compile(r"^[0-9]{1,20}$")


class InvalidInput(ValueError):
    def __init__(self, field: str, message: str):
        super().__init__(message)
        self.field = field
        self.message = message

    def to_dict(self) -> dict:
        return {"field": self.field, "message": self.message}


def external_id(value, field="ext") -> str:
    if value is None or str(value).strip() == "":
        raise InvalidInput(field, "Enter a subject ID, for example S000001.")
    v = str(value).strip()
    if not _EXT.match(v):
        raise InvalidInput(field, "A subject ID is 1 to 64 letters, digits or . _ : - characters.")
    return v


def numeric_id(value, field: str, what: str) -> str:
    if value is None or str(value).strip() == "":
        raise InvalidInput(field, "Enter the %s." % what)
    v = str(value).strip()
    if not _ID.match(v) or int(v) >= 2 ** 64:
        raise InvalidInput(field, "The %s is a whole number (digits only)." % what)
    return v


def day(value, field: str) -> str:
    if value is None or str(value).strip() == "":
        raise InvalidInput(field, "Enter a date as YYYY-MM-DD.")
    v = str(value).strip()
    try:
        d = datetime.date.fromisoformat(v)
    except ValueError:
        raise InvalidInput(field, "'%s' is not a date: use YYYY-MM-DD, for example 2027-03-05." % v) from None
    if len(v) != 10 or d.year < 1970:
        raise InvalidInput(field, "Use YYYY-MM-DD with a year from 1970, for example 2027-03-05.")
    return v


def tx_time(value, field: str = "k") -> str:
    """Transaction time: a date (start of that day, simulated clock) or microseconds."""
    if value is None or str(value).strip() == "":
        raise InvalidInput(field, "Enter a transaction time: a date YYYY-MM-DD or microseconds.")
    v = str(value).strip()
    if _TX.match(v):
        return v
    try:
        return day(v, field)
    except InvalidInput:
        raise InvalidInput(field, "'%s' is not a transaction time: use YYYY-MM-DD or microseconds." % v) from None


def mode(value) -> str:
    v = (value or "").strip()
    if v not in MODES:
        raise InvalidInput("mode", "Mode must be one of: %s." % ", ".join(MODES))
    return v


# -- Prompt 18 (ADR-27): record, hold and audit inputs --------------------------------
_TOKEN = re.compile(r"^[0-9a-f]{32}$")
MAX_PAYLOAD = 4096


def payload(value, field: str = "payload") -> str:
    """The console sends JSON objects (as the demo does), so the timeline can label them."""
    if value is None or str(value).strip() == "":
        raise InvalidInput(field, "Enter the payload, a JSON object such as {\"field\":\"cgpa\",\"value\":9.2}.")
    v = str(value).strip()
    if len(v) > MAX_PAYLOAD:
        raise InvalidInput(field, "The payload is at most %d characters." % MAX_PAYLOAD)
    try:
        parsed = json.loads(v)
    except ValueError:
        parsed = None
    if not isinstance(parsed, dict):
        raise InvalidInput(field, "The payload must be a JSON object, for example {\"field\":\"cgpa\",\"value\":9.2}.")
    return v


def policy_class(value) -> str:
    if value is None or str(value).strip() == "":
        return "0"
    v = str(value).strip()
    if v not in ("0", "1"):
        raise InvalidInput("policy_class", "The policy class is 0 or 1.")
    return v


def interval_end(start: str, end, field: str = "valid_to") -> str | None:
    """Optional end of a half-open interval [start, end): it must be after the start."""
    if end is None or str(end).strip() == "":
        return None
    e = day(end, field)
    if e <= start:   # YYYY-MM-DD strings compare in date order
        raise InvalidInput(field, "valid_to must be after valid_from: [%s, %s) excludes its end, so it would be "
                                  "empty. Leave it blank for an open end." % (start, e))
    return e


def scope(value) -> str:
    v = (value or "").strip() if isinstance(value, str) else ""
    if v not in ("SUBJECT", "RECORD"):
        raise InvalidInput("scope", "Scope must be SUBJECT or RECORD.")
    return v


def token(value) -> str:
    v = (value or "").strip().lower() if isinstance(value, str) else ""
    if not _TOKEN.match(v):
        raise InvalidInput("token", "A subject token is 32 hexadecimal characters.")
    return v


def seq(value, field: str = "seq") -> int:
    if isinstance(value, bool) or value is None:
        raise InvalidInput(field, "The sequence number is a whole number from 1.")
    try:
        n = int(str(value).strip())
    except ValueError:
        raise InvalidInput(field, "The sequence number is a whole number from 1.") from None
    if n < 0:
        raise InvalidInput(field, "The sequence number is a whole number from 1.")
    return n
