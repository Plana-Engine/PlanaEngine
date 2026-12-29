"""Uuid::from_name of plana_core in Python: the uuid of a scene, prefab or UI entity without "uuid" in its file."""

_MASK = (1 << 64) - 1


def _fnv1a64(data: bytes) -> int:
    value = 14695981039346656037
    for byte in data:
        value = ((value ^ byte) * 1099511628211) & _MASK
    return value


def _split_mix64(state: int) -> int:
    state = (state + 0x9E3779B97F4A7C15) & _MASK
    value = ((state ^ (state >> 30)) * 0xBF58476D1CE4E5B9) & _MASK
    value = ((value ^ (value >> 27)) * 0x94D049BB133111EB) & _MASK
    return value ^ (value >> 31)


def uuid_from_name(name: str) -> str:
    """The same text as Uuid::from_name(name).to_string()."""
    data = name.encode("utf-8")
    secondary = 0xCBF29CE484222325 ^ len(data)
    for byte in data:
        secondary = _split_mix64(secondary ^ ((byte + 0x9E3779B97F4A7C15) & _MASK))
    high = (_fnv1a64(data) & 0xFFFFFFFFFFFF0FFF) | 0x5000
    low = (secondary & 0x3FFFFFFFFFFFFFFF) | 0x8000000000000000
    text = f"{high:016x}{low:016x}"
    return f"{text[:8]}-{text[8:12]}-{text[12:16]}-{text[16:20]}-{text[20:]}"


def entity_uuid(entity: dict, name_prefix: str = "") -> str:
    """An entity entry's uuid: its "uuid", else the one NamePrefix + its name gives."""
    return entity.get("uuid") or uuid_from_name(f"{name_prefix}{entity.get('name', '')}")
