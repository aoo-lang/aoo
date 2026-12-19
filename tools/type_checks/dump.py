from typing import NotRequired, TypedDict


class Target(TypedDict):
    fileID: int
    index: int
    declarator: int


class Conversion(TypedDict):
    kind: str
    target: int


class Pattern(TypedDict):
    pattern: int
    arm: int
    variant: NotRequired[Target]
    binding: NotRequired[dict[str, int]]


class Statement(TypedDict):
    index: int
    type: int
    target: NotRequired[dict[str, str | int]]


class Expression(TypedDict):
    begin: int
    end: int
    type: int
    constantBits: NotRequired[str]
    compileTimeBranch: NotRequired[bool]
    builtin: NotRequired[str]
    stringSliceLength: NotRequired[int]
    category: NotRequired[str]
    receiver: NotRequired[str]
    target: NotRequired[Target]
    conversions: NotRequired[list[Conversion]]
    patterns: NotRequired[list[Pattern]]
    failures: NotRequired[list[Target]]
    instance: NotRequired[int]


class Discriminant(TypedDict):
    variant: Target
    value: str


class TypeEntry(TypedDict):
    tagType: NotRequired[int]
    discriminants: NotRequired[list[Discriminant]]
    id: int
    spelling: str


class ArgumentPack(TypedDict):
    slot: int
    start: int
    length: int


class ExpansionStep(TypedDict):
    site: int
    element: int


class Expansion(TypedDict):
    path: list[ExpansionStep]
    expressions: list[Expression]


class Instance(TypedDict):
    id: int
    arguments: list[int]
    signature: int
    expressions: list[Expression]
    argumentPacks: NotRequired[list[ArgumentPack]]
    runtimePacks: NotRequired[list[ArgumentPack]]
    expansions: NotRequired[list[Expansion]]


class Dump(TypedDict):
    file: str
    expressions: list[Expression]
    types: list[TypeEntry]
    instances: list[Instance]
    statements: list[Statement]