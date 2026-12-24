"""Nav2 on top of a running stack.

localization:=amcl  on a saved map (map:=file.yaml)
localization:=slam  while making the map

Every speed passes: controller or recovery -> velocity_smoother -> collision_monitor ->
cmd_vel_auto -> arbitrator -> supervisor -> driver. Nothing here publishes after the arbitrator.
"""
import os

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, OpaqueFunction
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import LifecycleNode, Node

SHARE = get_package_share_directory('ultrabot_navigation')


def setup(context):
    def argument(name):
        return LaunchConfiguration(name).perform(context)

    sim_time = {'use_sim_time': argument('use_sim_time') == 'true'}
    params = os.path.join(SHARE, 'config', 'navigation.yaml')

    def nav2(package, executable, name=None, remappings=(), **extra):
        return Node(package=package, executable=executable, name=name or executable,
                    parameters=[params, sim_time, extra], remappings=list(remappings), output='log')

    raw = ('cmd_vel', 'cmd_vel_nav')
    nodes = [
        nav2('nav2_controller', 'controller_server', remappings=[raw]),
        nav2('nav2_planner', 'planner_server'),
        nav2('nav2_behaviors', 'behavior_server', remappings=[raw]),
        nav2('nav2_velocity_smoother', 'velocity_smoother', remappings=[raw]),
        nav2('nav2_collision_monitor', 'collision_monitor'),
        nav2('nav2_bt_navigator', 'bt_navigator'),
    ]
    managed = ['controller_server', 'planner_server', 'behavior_server', 'velocity_smoother',
               'collision_monitor', 'bt_navigator']
    if argument('localization') == 'amcl':
        nodes += [nav2('nav2_map_server', 'map_server', yaml_filename=argument('map')),
                  nav2('nav2_amcl', 'amcl')]
        managed = ['map_server', 'amcl'] + managed
    elif argument('localization') == 'slam':
        nodes.append(LifecycleNode(
            package='slam_toolbox', executable='async_slam_toolbox_node', name='slam_toolbox',
            namespace='', output='log', parameters=[
                os.path.join(SHARE, 'config', 'slam.yaml'), sim_time,
                {'use_lifecycle_manager': True}]))
        managed = ['slam_toolbox'] + managed
    else:
        raise RuntimeError('localization must be amcl or slam')
    nodes.append(Node(
        package='nav2_lifecycle_manager', executable='lifecycle_manager', name='navigation_manager',
        output='log', parameters=[sim_time, {
            'autostart': True, 'node_names': managed, 'bond_timeout': 10.0}]))
    return nodes


def generate_launch_description():
    return LaunchDescription([
        DeclareLaunchArgument('localization', default_value='amcl'),
        DeclareLaunchArgument('map', default_value=os.path.join(SHARE, 'maps', 'clinic.yaml')),
        DeclareLaunchArgument('use_sim_time', default_value='false'),
        OpaqueFunction(function=setup),
    ])
