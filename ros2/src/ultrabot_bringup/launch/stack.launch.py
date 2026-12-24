"""Safety chain of agv-platform on a virtual robot. No hardware is reachable from here.

backend:=virtual  own physics, lidar and IMU (needs no simulator)
backend:=joints   wheel joints of an external simulator
keystore:=DIR     every process with its own key and rights (ros2 run ultrabot_safety make_keystore DIR)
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
    keystore = LaunchConfiguration('keystore').perform(context)
    security = {'ROS_SECURITY_KEYSTORE': keystore, 'ROS_SECURITY_ENABLE': 'true',
                'ROS_SECURITY_STRATEGY': 'Enforce'} if keystore else {}

    def node(package, executable, enclave, parameters, name=None, env=None):
        arguments = ['--ros-args', '--enclave', f'/ultrabot/{enclave}'] if keystore else []
        return Node(package=package, executable=executable, name=name, parameters=parameters,
                    arguments=arguments, additional_env={**security, **(env or {})}, output='screen')

    driver = 'virtual_robot' if backend == 'virtual' else 'joint_robot'
    return [
        node('ultrabot_drivers', driver, 'driver', robot_params),
        node('ultrabot_drivers', 'wheel_odometry', 'odometry', robot_params),
        node('somanet', 'safety_supervisor_node', 'supervisor', [sim_time], 'safety_supervisor',
             supervisor_env),
        node('somanet', 'command_arbitrator_node', 'arbitrator', [sim_time], 'command_arbitrator'),
        node('ultrabot_bringup', 'virtual_operator', 'operator', [sim_time]),
        node('ultrabot_bringup', 'bringup_manager', 'manager', [sim_time]),
    ]


def generate_launch_description():
    return LaunchDescription([
        DeclareLaunchArgument('backend', default_value='virtual'),
        DeclareLaunchArgument('use_sim_time', default_value='false'),
        DeclareLaunchArgument('robot_params', default_value='', description='More parameters'),
        DeclareLaunchArgument('keystore', default_value='', description='SROS2 keystore'),
        OpaqueFunction(function=setup),
    ])
