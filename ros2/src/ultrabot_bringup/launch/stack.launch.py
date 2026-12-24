"""Safety chain of agv-platform on a virtual robot. No hardware is reachable from here.

backend:=virtual  own physics, lidar and IMU (needs no simulator)
backend:=joints   wheel joints of an external simulator
"""
import os
import tempfile

from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument, OpaqueFunction
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node
from ultrabot_safety.sim_certificate import make_overlay


def setup(context):
    backend = LaunchConfiguration('backend').perform(context)
    if backend not in ('virtual', 'joints'):
        raise RuntimeError('backend must be virtual or joints')
    sim_time = {'use_sim_time': LaunchConfiguration('use_sim_time').perform(context) == 'true'}
    params = os.path.join(get_package_share_directory('ultrabot_bringup'), 'config', 'robot.yaml')
    extra = LaunchConfiguration('robot_params').perform(context)
    robot_params = [params] + ([extra] if extra else []) + [sim_time]
    # The supervisor refuses the expired upstream certificate, and must. Simulation gets its own.
    overlay = make_overlay(tempfile.mkdtemp(prefix='ultrabot_sim_certificate_'))
    supervisor_env = {
        'AMENT_PREFIX_PATH': overlay + os.pathsep + os.environ['AMENT_PREFIX_PATH']}
    return [
        Node(package='ultrabot_drivers',
             executable='virtual_robot' if backend == 'virtual' else 'joint_robot',
             parameters=robot_params, output='screen'),
        Node(package='ultrabot_drivers', executable='wheel_odometry', parameters=robot_params,
             output='screen'),
        Node(package='somanet', executable='safety_supervisor_node', name='safety_supervisor',
             parameters=[sim_time], additional_env=supervisor_env, output='screen'),
        Node(package='somanet', executable='command_arbitrator_node', name='command_arbitrator',
             parameters=[sim_time], output='screen'),
        Node(package='ultrabot_bringup', executable='virtual_operator', parameters=[sim_time],
             output='screen'),
        Node(package='ultrabot_bringup', executable='bringup_manager', parameters=[sim_time],
             output='screen'),
    ]


def generate_launch_description():
    return LaunchDescription([
        DeclareLaunchArgument('backend', default_value='virtual'),
        DeclareLaunchArgument('use_sim_time', default_value='false'),
        DeclareLaunchArgument('robot_params', default_value='', description='More parameters'),
        OpaqueFunction(function=setup),
    ])
