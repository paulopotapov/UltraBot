"""The simulated robot finds out where it is.

    ros2 launch ultrabot_localization localization.launch.py mode:=mapping       # makes a map
    ros2 launch ultrabot_localization localization.launch.py [map:=FILE.yaml]    # uses one

x, y, yaw  where the robot is on the map at the start, about. A map starts where the robot stood when
           it was made. The scanner corrects an error of some decimetres, not of a room.
Every argument of ultrabot_simulation/simulation.launch.py works here too.
"""
import os

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, IncludeLaunchDescription, OpaqueFunction
from launch.launch_description_sources import PythonLaunchDescriptionSource
from launch.substitutions import LaunchConfiguration
from ultrabot_bringup.chain import Chain

SHARE = get_package_share_directory('ultrabot_localization')


def setup(context):
    def argument(name):
        return LaunchConfiguration(name).perform(context)

    chain = Chain(context)
    params = os.path.join(SHARE, 'config', 'localization.yaml')
    nodes = [chain.node('ultrabot_localization', 'wheel_odometry', 'odometry')]
    if argument('mode') == 'mapping':
        nodes.append(chain.node('slam_toolbox', 'async_slam_toolbox_node', 'slam', name='slam_toolbox',
                                parameters=[os.path.join(SHARE, 'config', 'slam.yaml')]))
        # On Humble it is not a lifecycle node, and starts by itself
        managed = ['slam_toolbox'] if os.environ['ROS_DISTRO'] != 'humble' else []
    elif argument('mode') == 'localization':
        start = {f'initial_pose.{name}': float(argument(name)) for name in ('x', 'y', 'yaw')}
        nodes += [
            chain.node('nav2_map_server', 'map_server', 'map_server', name='map_server',
                       parameters=[params, {'yaml_filename': os.path.abspath(argument('map'))}]),
            chain.node('nav2_amcl', 'amcl', 'amcl', name='amcl',
                       parameters=[params, {'set_initial_pose': True, **start}])]
        managed = ['map_server', 'amcl']
    else:
        raise RuntimeError('mode must be mapping or localization')
    if managed:
        # No bond: when one process ends, the launch file ends all
        nodes.append(chain.node(
            'nav2_lifecycle_manager', 'lifecycle_manager', 'localization_manager', name='localization_manager',
            parameters=[{'autostart': True, 'node_names': managed, 'bond_timeout': 0.0}]))
    return nodes


def generate_launch_description():
    simulation = os.path.join(
        get_package_share_directory('ultrabot_simulation'), 'launch', 'simulation.launch.py')
    return LaunchDescription([
        DeclareLaunchArgument('mode', default_value='localization'),
        DeclareLaunchArgument('map', default_value=os.path.join(SHARE, 'maps', 'clinic.yaml')),
        *(DeclareLaunchArgument(name, default_value='0.0') for name in ('x', 'y', 'yaw')),
        IncludeLaunchDescription(
            PythonLaunchDescriptionSource(simulation), launch_arguments={'driver_tf': 'false'}.items()),
        OpaqueFunction(function=setup),
    ])
