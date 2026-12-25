"""The safety chain of agv-platform on a robot without hardware, in an empty room.

    ros2 launch ultrabot_bringup virtual_robot.launch.py [keystore:=DIRECTORY]

The supervisor holds the robot until somebody calls /operator/reset. If one process ends, all end.
keystore: made with `make_keystore DIRECTORY --simulation`. Without it nothing is protected.
drive_fault_at_start: for example refuse_initialize, to see a robot whose drives do not answer.
"""
from launch import LaunchDescription
from launch.actions import OpaqueFunction
from ultrabot_bringup.chain import ARGUMENTS, Chain


def generate_launch_description():
    return LaunchDescription([
        *ARGUMENTS, OpaqueFunction(function=lambda context: Chain(context).start('virtual_robot'))])
