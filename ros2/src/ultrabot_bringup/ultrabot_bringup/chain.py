"""Starts the supervisor, the arbitrator and an operator around a simulated robot."""
import functools
import os
import shutil
import tempfile

from launch.actions import DeclareLaunchArgument, EmitEvent, RegisterEventHandler
from launch.event_handlers import OnProcessExit, OnShutdown
from launch.events import Shutdown
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node
from ultrabot_bringup.simulation_certificate import make_overlay

ARGUMENTS = [
    DeclareLaunchArgument('keystore', default_value=''),
    DeclareLaunchArgument('drive_fault_at_start', default_value='none'),
]


class Chain:
    def __init__(self, context):
        keystore = LaunchConfiguration('keystore').perform(context)
        self._context = context
        # Never what the shell happened to have: with a keystore everything is protected, or fails
        self._security = {'ROS_SECURITY_ENABLE': 'true' if keystore else 'false'}
        if keystore:
            self._security.update(
                ROS_SECURITY_KEYSTORE=os.path.abspath(keystore), ROS_SECURITY_STRATEGY='Enforce')

    @functools.cached_property
    def folder(self):
        """For files of this run. `start` removes it at the end."""
        return tempfile.mkdtemp(prefix='ultrabot_simulation_')

    def node(self, package, executable, enclave, arguments=(), env=None, **options):
        protected = self._security['ROS_SECURITY_ENABLE'] == 'true'
        ros = ['--ros-args', '--enclave', f'/ultrabot/{enclave}'] if protected else []
        return Node(package=package, executable=executable, arguments=[*arguments, *ros],
                    additional_env={**self._security, **(env or {})}, output='screen', **options)

    def start(self, robot, parameters=None):
        """Return the actions that run `robot`, a program of ultrabot_drivers, with everything around it."""
        drive_fault = LaunchConfiguration('drive_fault_at_start').perform(self._context)
        certificate = make_overlay(os.path.join(self.folder, 'certificate'))
        supervisor = {'AMENT_PREFIX_PATH': certificate + os.pathsep + os.environ['AMENT_PREFIX_PATH']}
        return [
            RegisterEventHandler(OnShutdown(
                on_shutdown=lambda *_: shutil.rmtree(self.folder, ignore_errors=True))),
            RegisterEventHandler(OnProcessExit(on_exit=_end_all)),
            self.node('ultrabot_drivers', robot, 'virtual_robot', parameters=[{
                # A name only: there is no EtherCAT code in these programs
                'ethercat_interface': 'virtual',
                'drive_fault_at_start': drive_fault, **(parameters or {})}]),
            self.node('ultrabot_bringup', 'virtual_operator', 'virtual_operator'),
            self.node('somanet', 'safety_supervisor_node', 'supervisor', ['--autostart'], env=supervisor),
            self.node('somanet', 'command_arbitrator_node', 'arbitrator', ['--autostart']),
        ]


def _end_all(event, context):
    if event.process_name.startswith('create-') and event.returncode == 0:
        return None  # it has put the robot into Gazebo, and is done
    return EmitEvent(event=Shutdown(reason=f'{event.process_name} ended'))
