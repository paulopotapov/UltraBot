"""The safety chain of agv-platform on a robot without hardware.

    ros2 launch ultrabot_bringup virtual_robot.launch.py [keystore:=DIRECTORY]

The supervisor holds the robot until somebody calls /operator/reset. If one process ends, all end.
keystore: made with `make_keystore DIRECTORY --simulation`. Without it nothing is protected.
drive_fault_at_start: for example refuse_initialize, to see a robot whose drives do not answer.
"""
import os
import shutil
import tempfile

from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, EmitEvent, OpaqueFunction, RegisterEventHandler
from launch.event_handlers import OnProcessExit, OnShutdown
from launch.events import Shutdown
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node
from ultrabot_bringup.simulation_certificate import make_overlay


def setup(context):
    keystore = LaunchConfiguration('keystore').perform(context)
    # Never what the shell happened to have: with a keystore everything is protected, or fails
    security = {'ROS_SECURITY_ENABLE': 'true' if keystore else 'false'}
    if keystore:
        security.update(ROS_SECURITY_KEYSTORE=os.path.abspath(keystore), ROS_SECURITY_STRATEGY='Enforce')
    folder = tempfile.mkdtemp(prefix='ultrabot_simulation_')
    certificate = make_overlay(folder)
    supervisor = {'AMENT_PREFIX_PATH': certificate + os.pathsep + os.environ['AMENT_PREFIX_PATH']}

    def node(package, executable, enclave, arguments=(), parameters=None, env=None):
        ros = ['--ros-args', '--enclave', f'/ultrabot/{enclave}'] if keystore else []
        return Node(package=package, executable=executable, arguments=[*arguments, *ros],
                    parameters=parameters, additional_env={**security, **(env or {})}, output='screen')

    return [
        RegisterEventHandler(OnShutdown(on_shutdown=lambda *_: shutil.rmtree(folder, ignore_errors=True))),
        node('ultrabot_drivers', 'virtual_robot', 'virtual_robot', parameters=[{
            # A name only: there is no EtherCAT code in this program
            'ethercat_interface': 'virtual',
            'drive_fault_at_start': LaunchConfiguration('drive_fault_at_start').perform(context)}]),
        node('ultrabot_bringup', 'virtual_operator', 'virtual_operator'),
        node('somanet', 'safety_supervisor_node', 'supervisor', ['--autostart'], env=supervisor),
        node('somanet', 'command_arbitrator_node', 'arbitrator', ['--autostart']),
    ]


def generate_launch_description():
    return LaunchDescription([
        DeclareLaunchArgument('keystore', default_value=''),
        DeclareLaunchArgument('drive_fault_at_start', default_value='none'),
        RegisterEventHandler(OnProcessExit(
            on_exit=lambda event, context: EmitEvent(event=Shutdown(reason=f'{event.process_name} ended')))),
        OpaqueFunction(function=setup),
    ])
