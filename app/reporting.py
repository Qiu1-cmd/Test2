"""Validate public report text and remove citation metadata from its display."""

import re


EVALUATION_LIMIT = 100
GUIDANCE_LIMIT = 50
_REFERENCE_SECTION = re.compile(r"^[\s【\[—─#*-]*(?:参考来源|参考文献|引用文献)\s*[】\]：:—─]*", re.M)
_NUMBERED_CITATION = re.compile(r"[\[［【]\s*R\d+(?:\s*[,，、]\s*R?\d+)*\s*[\]］】]", re.I)
_BOOK_CITATION = re.compile(r"(?:根据|依据|参见|详见|见|据|引自)?\s*《[^》\r\n]+》\s*(?:第\s*\d+(?:\s*[-–—至~]\s*\d+)?\s*页)?")


def without_citations(text: str) -> str:
    source_start = _REFERENCE_SECTION.search(text)
    if source_start:
        text = text[:source_start.start()]
    text = _BOOK_CITATION.sub("", _NUMBERED_CITATION.sub("", text))
    return text.strip().lstrip("，、；,; ")


def report_text(evaluation: str, guidance: str) -> str:
    return f"评价结果：{evaluation}\n指导建议：{guidance}"


def validate_report(data: object) -> str | None:
    if not isinstance(data, dict):
        return None
    sections = []
    for key, limit in (("evaluation", EVALUATION_LIMIT), ("guidance", GUIDANCE_LIMIT)):
        value = data.get(key)
        if not isinstance(value, str):
            return None
        clean = " ".join(without_citations(value).splitlines())
        if not clean or len(clean) > limit or re.search(r"(?:评价结果|指导建议)\s*[：:]", clean):
            return None
        sections.append(clean)
    return report_text(*sections)


def metric_text(value: float | None, grade: str | None) -> str:
    if value is None:
        return "不可计算"
    return f"{value:.3f}（{grade or '未分级'}）"
