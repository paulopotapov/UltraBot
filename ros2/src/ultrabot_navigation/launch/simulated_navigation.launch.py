"""The simulated clinic plus navigation: simulator:=gazebo|virtual localization:=amcl|slam."""
import os

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, IncludeLaunchDescription
from launch.launch_description_sources import PythonLaunchDescriptionSource
from launch.substitutions import LaunchConfiguration, PythonExpression


def include(package, name, **arguments):
    return IncludeLaunchDescription(
        PythonLaunchDescriptionSource(
            os.path.join(get_package_share_directory(package), 'launch', name)),
        launch_arguments=arguments.items())


def generate_launch_description():
    simulator = LaunchConfiguration('simulator')
    return LaunchDescription([
        DeclareLaunchArgument('simulator', default_value='gazebo'),
        DeclareLaunchArgument('localization', default_value='amcl'),
        include('ultrabot_simulation', 'simulation.launch.py', simulator=simulator),
        include('ultrabot_navigation', 'navigation.launch.py',
                localization=LaunchConfiguration('localization'),
                use_sim_time=PythonExpression(["'true' if '", simulator, "' == 'gazebo' else 'false'"])),
    ])
