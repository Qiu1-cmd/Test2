"""按优势种群判断方法计算群落指标和等级。"""
from __future__ import annotations

import math
from dataclasses import dataclass

# 《优势种群判断方法2026.8.17》。分级用舍入前的值和左闭下限。
THRESHOLD_DOMINANT = 0.02
GRADE_THRESHOLDS = {
    "shannon": (1.0, 1.5, 3.0),
    "margalef": (1.5, 2.5, 4.0),
    "pielou": (0.4, 0.6, 0.8),
}
GRADE_LABELS = ("差", "中", "良", "优")

# 绝对优势种群：本项目的自定义分档（该文献未定义），仍按 10%
THRESHOLD_ABSOLUTE = 0.10


@dataclass
class SpeciesMetric:
    name: str
    concentration: float
    relative: float          # 0~1
    dominance: float = 0.0   # Y = (n_i/N) × f_i

    @property
    def is_dominant(self) -> bool:
        return self.dominance >= THRESHOLD_DOMINANT

    @property
    def is_absolute(self) -> bool:
        return self.relative >= THRESHOLD_ABSOLUTE

    @property
    def percent(self) -> float:
        return self.relative * 100


@dataclass
class MetricsResult:
    total: float
    species_count: int
    shannon_h: float
    rows: list[SpeciesMetric]        # 按浓度降序
    dominant: list[str]
    absolute: list[str]
    margalef_d: float | None = None  # D = (S-1)/lnN
    pielou_j: float | None = None    # J = H'/ln(S)
    individual_count: int | None = None
    shannon_grade: str | None = None
    margalef_grade: str | None = None
    pielou_grade: str | None = None


def grade(indicator: str, value: float | None) -> str | None:
    # 方法文档将 J 的末档上限写为 <1，J=1 保留数值但不套用分级。
    if value is None or (indicator == "pielou" and value >= 1):
        return None
    return GRADE_LABELS[sum(value >= limit for limit in GRADE_THRESHOLDS[indicator])]


def compute(species: dict[str, float], freq: dict[str, float] | None = None,
            *, individual_count: int | None = None) -> MetricsResult:
    """freq：各物种的出现频率 f_i（0~1）。单样本时缺省为 1.0。"""
    positive = {k: v for k, v in species.items() if v > 0}
    total = sum(positive.values())

    if total <= 0:
        return MetricsResult(0.0, 0, 0.0, [], [], [])

    freq = freq or {}
    rows = []
    for k, v in sorted(positive.items(), key=lambda x: -x[1]):
        rel = v / total
        rows.append(SpeciesMetric(name=k, concentration=v, relative=rel,
                                  dominance=rel * freq.get(k, 1.0)))

    s_count = len(rows)
    shannon = -sum(r.relative * math.log(r.relative) for r in rows if r.relative > 0)

    # N 只接受此次检测的实测总个体数。
    margalef = None
    if type(individual_count) is int and individual_count > 1 and individual_count >= s_count:
        margalef = (s_count - 1) / math.log(individual_count)
    # Pielou 均匀度：J = H'/ln(S)
    pielou = min(1.0, shannon / math.log(s_count)) if s_count > 1 else None
    if pielou is not None and math.isclose(pielou, 1.0, rel_tol=0.0, abs_tol=1e-15):
        pielou = 1.0

    return MetricsResult(
        total=total,
        species_count=s_count,
        shannon_h=round(shannon, 3),
        rows=rows,
        dominant=[r.name for r in rows if r.is_dominant],
        absolute=[r.name for r in rows if r.is_absolute],
        margalef_d=round(margalef, 3) if margalef is not None else None,
        pielou_j=round(pielou, 3) if pielou is not None else None,
        individual_count=individual_count,
        shannon_grade=grade("shannon", shannon),
        margalef_grade=grade("margalef", margalef),
        pielou_grade=grade("pielou", pielou),
    )


def compute_sample(sample) -> MetricsResult:
    frequencies = sample.frequencies
    if frequencies is not None and set(frequencies) != {k for k, v in sample.species.items() if v > 0}:
        frequencies = None
    return compute(sample.species, frequencies, individual_count=sample.individual_count)


def compute_record(record) -> MetricsResult:
    from app.parser import parse

    sample = parse(record.raw_text)
    sample.species = record.species
    return compute_sample(sample)
