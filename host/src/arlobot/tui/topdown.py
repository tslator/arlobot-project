"""topdown.py — the top-down dead-reckoning canvas (right stack, bottom half).

:class:`TopDownPane` draws the host-side DR estimate on a Braille-dot
canvas (each cell is 2×4 dots, so the plot is ~2× the horizontal and 4×
the vertical resolution of the cell grid). The pane renders a faint
grid, a fading trail of recent poses (older = dimmer), a robot sprite
(a filled circle with a wheel nub on each flank, rotated to the yaw
octant) drawn as a cluster of Braille dots, and velocity dots ahead of
the robot along its heading.

The pose is *always* a dead-reckoning estimate: the title line carries
``pose: ESTIMATED (DR)`` and the builder emits it unconditionally, so no
view state (disconnected, link-lost, estop-latched, narrow fallback) can
suppress it — the same guarantee :class:`~arlobot.console.pose.Pose`
makes at the data layer (``estimated=True`` always).

The pane owns no clock and touches no link: the app integrates each
STATUS sample with its :class:`~arlobot.console.PoseEstimator` on the UI
thread and hands the result to :meth:`TopDownPane.note_pose`, so the
render is a pure function of (trail, pose, v, size, scale mode) — which
is what makes the snapshot tests deterministic.

Scale: auto-fit (default) recomputes meters/cell from the trail bounds
each rebuild; ``t`` toggles a fixed scale. Below ``NARROW_COLS`` terminal
columns the canvas would be unreadable, so the pane collapses to a
one-line pose strip (x, y, yaw, v) that still carries the ESTIMATED
marker.

Coordinate convention (protocol §4.1): ``x`` forward maps to screen up,
``y`` left maps to screen left, ``yaw`` is CCW-positive — so yaw 0 faces
up and yaw +90° faces left.
"""

from __future__ import annotations

import math
from collections import deque
from collections.abc import Iterator

from rich.segment import Segment
from rich.style import Style
from textual.strip import Strip
from textual.widget import Widget

from arlobot.console import Pose

#: Below this many columns the canvas collapses to the one-line pose strip.
NARROW_COLS = 100

#: Trail capacity (poses kept for the fading tail).
TRAIL_MAX = 48

#: Meters per cell in fixed-scale mode (``t`` toggles auto-fit <-> fixed).
FIXED_SCALE_M_PER_CELL = 0.25

#: Smallest dot size in meters — caps auto-fit zoom so a parked robot
#: (zero trail span) does not zoom to an absurd scale.
MIN_M_PER_DOT = 0.01

#: World margin (meters) added around the trail bounds by auto-fit.
FIT_MARGIN_M = 0.5

#: Grid spacing in dots (8 dots = 4 cells horizontally, 4 = 1 row).
GRID_DOTS_X = 8
GRID_DOTS_Y = 4

#: Velocity dots: none below this |v| (m/s); one per ~0.3 m/s above.
_V_DOT_FLOOR = 0.05
_V_DOT_STEP = 0.3
_V_DOTS_MAX = 3

# Braille dot bit for a dot at (x in 0..1, y in 0..3) inside a cell.
# Dot numbering is the standard braille pattern:
#   1 4       bits: left column y=0..2 -> 0,1,2; right column -> 3,4,5;
#   2 5       bottom row -> 6 (left), 7 (right).
#   3 6
#   7 8
_DOT_BITS = {(x, y): (y + 3 * x if y < 3 else 6 + x) for x in (0, 1) for y in range(4)}

# -- robot sprite -----------------------------------------------------------------
#
# The robot is drawn as a cluster of Braille dots around its pose dot: a
# filled circle (the round body, as seen from above) with a short bar on
# each flank (the two wheels of the differential drive). Dot coordinates
# are (dx, dy) in dot units, x right and y up on screen, relative to the
# pose dot; the base shape faces screen-up (yaw 0). One variant per yaw
# octant is precomputed by rotating the base dots (see
# :func:`_rotate_dots`). The shape mirrors firmware/robot-glyph.png.

#: Body radius in dots; a dot at (x, y) is body if x*x + y*y <= this.
_BODY_R2 = 9

#: Half-width of the wheel bars in dots (bars sit just outside the body).
_WHEEL_X = 4

#: Wheel bar half-height in dots (bars span -_WHEEL_Y .. +_WHEEL_Y).
_WHEEL_Y = 1


def _base_robot_dots() -> frozenset[tuple[int, int]]:
    """Body + wheel dots for the yaw-0 (facing screen-up) sprite."""
    radius = math.isqrt(_BODY_R2)
    body = {
        (x, y)
        for x in range(-radius, radius + 1)
        for y in range(-radius, radius + 1)
        if x * x + y * y <= _BODY_R2
    }
    wheels = {
        (x, y) for y in range(-_WHEEL_Y, _WHEEL_Y + 1) for x in (-_WHEEL_X, _WHEEL_X)
    }
    return frozenset(body | wheels)


def _rotate_dots(
    dots: frozenset[tuple[int, int]], octant: int
) -> frozenset[tuple[int, int]]:
    """Rotate a dot set by ``octant`` * 45° CCW, rounding to dot centers.

    Dots are ~square on the Braille canvas, so rotating the integer dot
    offsets directly (with rounding) keeps the silhouette true at every
    octant; the circle is rotation-invariant and only the wheels move.
    """
    if octant == 0:
        return dots
    angle = octant * math.pi / 4.0
    cos_t, sin_t = math.cos(angle), math.sin(angle)
    return frozenset(
        (round(x * cos_t - y * sin_t), round(x * sin_t + y * cos_t)) for x, y in dots
    )


#: Sprite dot sets by yaw octant (yaw CCW from +x, and +x is screen-up).
_ROBOT_SPRITES = tuple(_rotate_dots(_base_robot_dots(), octant) for octant in range(8))

# Trail fade buckets, oldest (dimmest) to newest (brightest).
_TRAIL_STYLES = (
    Style(dim=True, color="cyan"),
    Style(color="cyan"),
    Style(color="bright_cyan"),
    Style(bold=True, color="bright_cyan"),
)
_GRID_STYLE = Style(dim=True, color="cyan")
_VEL_STYLE = Style(color="yellow")
_ROBOT_STYLE = Style(bold=True, color="green")
_EST_STYLE = Style(bold=True, color="yellow")

_ESTIMATED_LABEL = "ESTIMATED (DR)"


def _yaw_degrees(yaw_rad: float) -> int:
    """Whole degrees in (-180, 180] for the pose strip."""
    deg = round(math.degrees(yaw_rad))
    if deg <= -180:
        deg += 360
    elif deg > 180:
        deg -= 360
    return deg


class TopDownPane(Widget):
    """Braille top-down canvas of the DR pose, trail, and heading.

    Feed it from the UI thread only (same single-thread rule as the rest
    of the TUI widgets): :meth:`note_pose` after each estimator update,
    :meth:`reset_pose` on ``r``, :meth:`toggle_scale` on ``t``.
    """

    def __init__(self, *, trail_max: int = TRAIL_MAX, **kwargs) -> None:
        super().__init__(**kwargs)
        self._trail: deque[tuple[Pose, float]] = deque(maxlen=trail_max)
        self._pose = Pose(x=0.0, y=0.0, yaw=0.0)
        self._v_meas = 0.0
        self._auto_fit = True
        self._lines: list[Strip] | None = None

    # -- UI-thread update entry points -----------------------------------------

    def note_pose(self, pose: Pose, v_meas: float) -> None:
        """Record one integrated pose (app calls this per STATUS_UPDATED)."""
        self._pose = pose
        self._v_meas = v_meas
        self._trail.append((pose, v_meas))
        self._invalidate()

    def reset_pose(self, pose: Pose) -> None:
        """Adopt a freshly zeroed pose and drop the trail (the ``r`` key)."""
        self._pose = pose
        self._v_meas = 0.0
        self._trail.clear()
        self._invalidate()

    def toggle_scale(self) -> None:
        """Flip auto-fit <-> fixed scale (the ``t`` key)."""
        self._auto_fit = not self._auto_fit
        self._invalidate()

    # -- read-only views (tests, future panes) ----------------------------------

    @property
    def pose(self) -> Pose:
        return self._pose

    @property
    def trail(self) -> tuple[tuple[Pose, float], ...]:
        return tuple(self._trail)

    @property
    def auto_fit(self) -> bool:
        return self._auto_fit

    # -- rendering ---------------------------------------------------------------

    def on_resize(self, event) -> None:  # Textual ResizeEvent
        self._invalidate()

    def _invalidate(self) -> None:
        self._lines = None
        self.refresh()

    def render_line(self, y: int) -> Strip:
        if self._lines is None:
            self._lines = self._build()
        if y < len(self._lines):
            return self._lines[y]
        return Strip([])

    def rendered_text(self) -> str:
        """Plain text of every rendered line (test/debug view of the pane)."""
        if self._lines is None:
            self._lines = self._build()
        return "\n".join(strip.text for strip in self._lines)

    def _build(self) -> list[Strip]:
        width, height = self.size.width, self.size.height
        if width <= 0 or height <= 0:
            return []
        # The fallback keys off the *terminal* width (the issue's ~100-column
        # rule): the pane is only a fraction of the screen, so its own width
        # would collapse the canvas in every ordinary terminal.
        if self.app.size.width < NARROW_COLS:
            lines = [self._pose_strip(width)]
            lines.extend(Strip([]) for _ in range(height - 1))
            return lines
        canvas_rows = max(0, height - 1)
        scale, m_per_dot, center = self._view(canvas_rows, width)
        cells = self._cells(canvas_rows, width, m_per_dot, center)
        lines = [self._title_strip(scale, width)]
        lines.extend(
            self._cell_row_strip(row, cells, width) for row in range(canvas_rows)
        )
        return lines

    # -- title / narrow strip ------------------------------------------------------

    def _title_segments(self, scale: float) -> Iterator[Segment]:
        """Title line: the ESTIMATED (DR) label is emitted unconditionally.

        No branch here can skip the label — every view state renders this
        same builder, which is what the parametrized test pins.
        """
        mode = "auto" if self._auto_fit else "fixed"
        yield Segment(f"top-down · scale {scale:.2f} m/cell {mode} · pose: ")
        yield Segment(_ESTIMATED_LABEL, _EST_STYLE)

    def _title_strip(self, scale: float, width: int) -> Strip:
        return Strip(list(self._title_segments(scale)), width)

    def _pose_segments(self) -> Iterator[Segment]:
        """Narrow-terminal fallback: one line, still carrying the marker."""
        yield Segment("pose: ")
        yield Segment(_ESTIMATED_LABEL, _EST_STYLE)
        yield Segment(
            f" · x {self._pose.x:+.2f} m y {self._pose.y:+.2f} m"
            f" yaw {_yaw_degrees(self._pose.yaw)}° v {self._v_meas:+.2f} m/s"
        )

    def _pose_strip(self, width: int) -> Strip:
        return Strip(list(self._pose_segments()), width)

    # -- world -> dot mapping --------------------------------------------------------

    def _view(self, rows: int, cols: int) -> tuple[float, float, tuple[float, float]]:
        """Return (m/cell, m/dot, (center_x, center_y)) for the canvas.

        A Braille cell is ~2:1 (h:w) on screen, so equal meters-per-dot on
        both dot axes keeps the world aspect true; the reported scale is
        horizontal meters per cell (2 dots).
        """
        dot_cols, dot_rows = 2 * cols, 4 * rows
        if not self._auto_fit:
            m_per_dot = FIXED_SCALE_M_PER_CELL / 2.0
            return FIXED_SCALE_M_PER_CELL, m_per_dot, (self._pose.x, self._pose.y)
        xs = [pose.x for pose, _ in self._trail] + [self._pose.x]
        ys = [pose.y for pose, _ in self._trail] + [self._pose.y]
        span_x = max(xs) - min(xs) + 2 * FIT_MARGIN_M
        span_y = max(ys) - min(ys) + 2 * FIT_MARGIN_M
        m_per_dot = max(span_x / dot_cols, span_y / dot_rows, MIN_M_PER_DOT)
        center = ((max(xs) + min(xs)) / 2.0, (max(ys) + min(ys)) / 2.0)
        return 2.0 * m_per_dot, m_per_dot, center

    def _dot_of(
        self,
        x_m: float,
        y_m: float,
        m_per_dot: float,
        center: tuple[float, float],
        rows: int,
        cols: int,
    ) -> tuple[int, int]:
        """World meters -> absolute (dot col, dot row) on the canvas.

        The view center sits at the canvas middle; +x is up (row
        decreases), +y is left (col decreases).
        """
        cx, cy = center
        col = cols + round(-(y_m - cy) / m_per_dot)
        row = 2 * rows - round((x_m - cx) / m_per_dot)
        return col, row

    # -- canvas composition -----------------------------------------------------------

    def _cells(
        self,
        rows: int,
        cols: int,
        m_per_dot: float,
        center: tuple[float, float],
    ) -> dict[tuple[int, int], list]:
        """Compose the cell buffer: grid, fading trail, velocity dots, robot.

        Keyed by cell (col, row); each entry is ``[bits, style]``. Later
        writers win over earlier ones (grid < trail < velocity < robot);
        dots landing in an already-drawn cell merge their bit into that
        cell, except the robot sprite, which *replaces* the cell it
        covers so nothing renders underneath the robot.
        """

        def put(dot_col: int, dot_row: int, style: Style) -> None:
            if not (0 <= dot_col < 2 * cols and 0 <= dot_row < 4 * rows):
                return
            key = (dot_col // 2, dot_row // 4)
            entry = cells.get(key)
            bit = 1 << _DOT_BITS[(dot_col % 2, dot_row % 4)]
            if entry is None:
                cells[key] = [bit, style]
            else:
                entry[0] |= bit
                entry[1] = style

        def put_robot(dot_col: int, dot_row: int) -> None:
            """Stamp one robot-sprite dot, claiming its whole cell."""
            if not (0 <= dot_col < 2 * cols and 0 <= dot_row < 4 * rows):
                return
            key = (dot_col // 2, dot_row // 4)
            bit = 1 << _DOT_BITS[(dot_col % 2, dot_row % 4)]
            entry = cells.get(key)
            if entry is None or key not in robot_cells:
                cells[key] = [bit, _ROBOT_STYLE]
                robot_cells.add(key)
            else:
                entry[0] |= bit

        cells: dict[tuple[int, int], list] = {}
        robot_cells: set[tuple[int, int]] = set()
        for dot_col in range(0, 2 * cols, GRID_DOTS_X):
            for dot_row in range(0, 4 * rows, GRID_DOTS_Y):
                put(dot_col, dot_row, _GRID_STYLE)
        n = len(self._trail)
        for rank, (pose, _) in enumerate(self._trail):
            style = _TRAIL_STYLES[
                min(len(_TRAIL_STYLES) - 1, rank * len(_TRAIL_STYLES) // max(1, n))
            ]
            put(
                *self._dot_of(pose.x, pose.y, m_per_dot, center, rows, cols),
                style,
            )
        scale = 2.0 * m_per_dot
        for k in range(1, self._velocity_dots() + 1):
            ahead = k * scale
            put(
                *self._dot_of(
                    self._pose.x + ahead * math.cos(self._pose.yaw),
                    self._pose.y + ahead * math.sin(self._pose.yaw),
                    m_per_dot,
                    center,
                    rows,
                    cols,
                ),
                _VEL_STYLE,
            )
        octant = round(self._pose.yaw / (math.pi / 4.0)) % 8
        center_col, center_row = self._dot_of(
            self._pose.x, self._pose.y, m_per_dot, center, rows, cols
        )
        for dx, dy in _ROBOT_SPRITES[octant]:
            # Sprite y is up on screen; dot rows increase downward.
            put_robot(center_col + dx, center_row - dy)
        return cells

    def _velocity_dots(self) -> int:
        speed = abs(self._v_meas)
        if speed < _V_DOT_FLOOR:
            return 0
        return min(_V_DOTS_MAX, 1 + int(speed / _V_DOT_STEP))

    def _cell_row_strip(
        self,
        row: int,
        cells: dict[tuple[int, int], list],
        width: int,
    ) -> Strip:
        segments: list[Segment] = []
        for col in range(width):
            entry = cells.get((col, row))
            if entry is None:
                segments.append(Segment(" "))
            else:
                bits, style = entry
                segments.append(Segment(chr(0x2800 + bits), style))
        return Strip(segments, width)
