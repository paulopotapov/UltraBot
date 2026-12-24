"""The states of a mission and what may lead from one to another. No ROS in here."""
from dataclasses import dataclass, field

IDLE, RUNNING, PAUSED, INTERRUPTED = 'IDLE', 'RUNNING', 'PAUSED', 'INTERRUPTED'
COMPLETED, CANCELLED, FAILED = 'COMPLETED', 'CANCELLED', 'FAILED'
ACTIVE = (RUNNING, PAUSED, INTERRUPTED)


@dataclass
class Stop:
    """A place to go to. `treat`: a real robot would be treating on the way there."""

    x: float
    y: float
    yaw: float
    treat: bool = False


@dataclass
class Mission:
    mission_id: str
    requested_by: str
    stops: list
    attempts_allowed: int = 3
    state: str = RUNNING
    detail: str = ''
    index: int = 0
    attempts: int = 0
    skipped: list = field(default_factory=list)

    @property
    def active(self):
        return self.state in ACTIVE

    @property
    def stop(self):
        return self.stops[self.index]

    def arrived(self):
        self.attempts = 0
        self._advance()

    def not_reached(self):
        """Try again, then leave the place out. Leaving out most of them is a failure."""
        self.attempts += 1
        if self.attempts >= self.attempts_allowed:
            self.attempts = 0
            self.skipped.append(self.index)
            self._advance()

    def _advance(self):
        self.index += 1
        if self.index < len(self.stops):
            return
        if 2 * len(self.skipped) >= len(self.stops):
            self._become(FAILED, f'{len(self.skipped)} of {len(self.stops)} places not reached')
        else:
            missed = f'{len(self.skipped)} places not reached' if self.skipped else ''
            self._become(COMPLETED, missed)

    def interrupt(self, why):
        if self.state in (RUNNING, PAUSED):
            self._become(INTERRUPTED, why)

    # Requests. Each returns why it is refused, or '' when it is done.

    def pause(self):
        if self.state != RUNNING:
            return f'the mission is {self.state}'
        self._become(PAUSED, 'requested')
        return ''

    def resume(self, obstacle):
        """`obstacle`: why the robot may not move now, or ''."""
        if self.state not in (PAUSED, INTERRUPTED):
            return f'the mission is {self.state}'
        if obstacle:
            return obstacle
        self.attempts = 0
        self._become(RUNNING, 'resumed')
        return ''

    def cancel(self):
        if not self.active:
            return f'the mission is {self.state}'
        self._become(CANCELLED, 'requested')
        return ''

    def _become(self, state, detail):
        self.state, self.detail = state, detail
