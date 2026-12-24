"""Brings the agv-platform nodes to active, in the only order that does not latch a safety stop.

The supervisor stops when a command arrives before the deadman, and when no command arrives for
0.5 s. So: driver, deadman, supervisor, and the arbitrator (which streams commands) right after.
Publishes `stack_ready` (latched). After that it only watches: it never restarts anything and never
clears a stop.
"""
import sys
import time

import rclpy
from lifecycle_msgs.msg import State, Transition
from lifecycle_msgs.srv import ChangeState, GetState
from rclpy.node import Node
from rclpy.qos import DurabilityPolicy, QoSProfile
from std_msgs.msg import Bool

DRIVER, SUPERVISOR, ARBITRATOR = 'somanet_driver', 'safety_supervisor', 'command_arbitrator'
CONFIGURE, ACTIVATE = Transition.TRANSITION_CONFIGURE, Transition.TRANSITION_ACTIVATE
DEACTIVATE = Transition.TRANSITION_DEACTIVATE


class BringupError(RuntimeError):
    pass


class BringupManager(Node):
    def __init__(self):
        super().__init__('bringup_manager')
        self._timeout = self.declare_parameter('timeout', 60.0).value
        self._stopped = self._held = False
        self.create_subscription(Bool, 'safety_stop', self._on_stop, 10)
        self.create_subscription(Bool, 'deadman_status', self._on_deadman, 10)
        latched = QoSProfile(depth=1, durability=DurabilityPolicy.TRANSIENT_LOCAL)
        self._ready = self.create_publisher(Bool, 'stack_ready', latched)
        self._ready.publish(Bool(data=False))
        names = (DRIVER, SUPERVISOR, ARBITRATOR)
        self._change = {n: self.create_client(ChangeState, f'{n}/change_state') for n in names}
        self._state = {n: self.create_client(GetState, f'{n}/get_state') for n in names}

    def _on_stop(self, message):
        self._stopped = message.data

    def _on_deadman(self, message):
        self._held = message.data

    def _call(self, client, request):
        if not client.wait_for_service(self._timeout):
            raise BringupError(f'{client.srv_name} did not appear')
        future = client.call_async(request)
        rclpy.spin_until_future_complete(self, future, timeout_sec=self._timeout)
        if future.result() is None:
            raise BringupError(f'{client.srv_name} did not answer')
        return future.result()

    def _transition(self, name, transition, attempts=1):
        request = ChangeState.Request()
        request.transition.id = transition
        for attempt in range(attempts):
            if self._call(self._change[name], request).success:
                return
            self._spin(1.0)
        raise BringupError(f'{name} refused transition {transition}; its own log says why')

    def _spin(self, seconds, until=lambda: False):
        end = time.monotonic() + seconds
        while time.monotonic() < end and not until():
            rclpy.spin_once(self, timeout_sec=0.05)
        return until()

    def bring_up(self):
        for name in (DRIVER, SUPERVISOR, ARBITRATOR):
            self._transition(name, CONFIGURE)
        # A simulator may still be loading, so the driver may need more than one try.
        self._transition(DRIVER, ACTIVATE, attempts=int(self._timeout))
        if not self._spin(self._timeout, lambda: self._held):
            raise BringupError('nobody holds the deadman')
        for attempt in range(3):
            self._stopped = False
            self._transition(SUPERVISOR, ACTIVATE)
            self._spin(0.15)  # for the supervisor to hear the deadman; it allows 0.5 s of silence
            self._transition(ARBITRATOR, ACTIVATE)
            if not self._spin(1.5, lambda: self._stopped):
                break
            # Discovery was slower than the supervisor allows. Nothing has moved yet.
            self.get_logger().warn('Stopped during start-up, starting the two nodes again')
            self._transition(ARBITRATOR, DEACTIVATE)
            self._transition(SUPERVISOR, DEACTIVATE)
            self._spin(0.5)  # it reports a stop when it is deactivated too
        else:
            raise BringupError('the supervisor keeps stopping at start-up')
        for name, client in self._state.items():
            state = self._call(client, GetState.Request()).current_state
            if state.id != State.PRIMARY_STATE_ACTIVE:
                raise BringupError(f'{name} is {state.label}')
        self._ready.publish(Bool(data=True))
        self.get_logger().info('Stack ready')


def main():
    rclpy.init()
    node = BringupManager()
    try:
        node.bring_up()
        rclpy.spin(node)
    except BringupError as error:
        node.get_logger().fatal(str(error))
        sys.exit(1)
    except (KeyboardInterrupt, rclpy.executors.ExternalShutdownException):
        pass
