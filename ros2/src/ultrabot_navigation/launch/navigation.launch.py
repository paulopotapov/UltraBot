"""The simulated robot drives to a place by itself.

    ros2 launch ultrabot_navigation navigation.launch.py [world:=clinic_changed]
    ros2 service call /operator/reset std_srvs/srv/Trigger
    ros2 run ultrabot_navigation go 5.2 0.0

Every speed passes: Nav2's controller or a recovery -> its velocity smoother -> its collision monitor
-> navigation -> arbitrator -> supervisor -> driver. Every argument of
ultrabot_localization/localization.launch.py works here too.
"""
import os

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import IncludeLaunchDescription, OpaqueFunction
from launch.launch_description_sources import PythonLaunchDescriptionSource
from ultrabot_bringup.chain import Chain


def setup(context):
    config = os.path.join(get_package_share_directory('ultrabot_navigation'), 'config')
    parameters = [os.path.join(config, 'navigation.yaml')]
    if os.environ['ROS_DISTRO'] == 'humble':
        parameters.append(os.path.join(config, 'navigation.humble.yaml'))
    chain = Chain(context)
    return [chain.node('ultrabot_navigation', 'nav2', 'nav2', parameters=parameters),
            chain.node('ultrabot_navigation', 'navigation', 'navigation')]


def generate_launch_description():
    localization = os.path.join(
        get_package_share_directory('ultrabot_localization'), 'launch', 'localization.launch.py')
    return LaunchDescription([
        IncludeLaunchDescription(PythonLaunchDescriptionSource(localization)),
        OpaqueFunction(function=setup),
    ])
