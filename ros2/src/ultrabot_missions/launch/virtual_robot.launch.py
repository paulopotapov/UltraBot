"""Everything: simulated clinic, safety chain, navigation and missions."""
import os

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, IncludeLaunchDescription
from launch.launch_description_sources import PythonLaunchDescriptionSource
from launch.substitutions import LaunchConfiguration, PythonExpression
from launch_ros.actions import Node
from launch_ros.parameter_descriptions import ParameterValue


def generate_launch_description():
    simulator = LaunchConfiguration('simulator')
    navigation = os.path.join(
        get_package_share_directory('ultrabot_navigation'), 'launch', 'simulated_navigation.launch.py')
    return LaunchDescription([
        DeclareLaunchArgument('simulator', default_value='gazebo'),
        DeclareLaunchArgument('log_directory', default_value='~/.ros/ultrabot_missions'),
        IncludeLaunchDescription(PythonLaunchDescriptionSource(navigation),
                                 launch_arguments={'simulator': simulator}.items()),
        Node(package='ultrabot_missions', executable='mission_executive', output='screen',
             parameters=[{
                 'use_sim_time': ParameterValue(
                     PythonExpression(["'", simulator, "' == 'gazebo'"]), value_type=bool),
                 'log_directory': LaunchConfiguration('log_directory')}]),
    ])
