"""The robot in the clinic, with the whole agv-platform safety chain.

simulator:=gazebo   physics, lidar and IMU of Gazebo Harmonic (Jazzy)
simulator:=virtual  the light simulation of ultrabot_drivers: no physics, no simulator needed
"""
import os
import tempfile

import xacro
import yaml
from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import (DeclareLaunchArgument, ExecuteProcess, IncludeLaunchDescription,
                            OpaqueFunction, SetEnvironmentVariable)
from launch.launch_description_sources import PythonLaunchDescriptionSource
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node
from ultrabot_simulation import layout as layouts


def write(suffix, text):
    with tempfile.NamedTemporaryFile('w', prefix='ultrabot_', suffix=suffix, delete=False) as file:
        file.write(text)
    return file.name


def setup(context):
    def argument(name):
        return LaunchConfiguration(name).perform(context)

    gazebo = argument('simulator') == 'gazebo'
    if not gazebo and argument('simulator') != 'virtual':
        raise RuntimeError('simulator must be gazebo or virtual')
    layout = layouts.load(argument('world'))
    x, y, yaw = layout['start']
    share = get_package_share_directory('ultrabot_description')
    urdf = xacro.process_file(os.path.join(share, 'urdf', 'ultrabot.urdf.xacro'),
                              mappings={'gazebo': str(gazebo).lower()}).toxml()
    sim_time = {'use_sim_time': gazebo}
    with open(os.path.join(share, 'config', 'geometry.yaml')) as file:
        geometry = {name: entry['value'] for name, entry in yaml.safe_load(file).items()}
    robot_params = write('.yaml', yaml.safe_dump({'virtual_sensors': {'ros__parameters': {
        'start_x': x, 'start_y': y, 'start_yaw': yaw, 'lidar_x': geometry['lidar_x'],
        'lidar_noise_stddev': geometry['lidar_noise'],
        'walls': [value for segment in layouts.segments(layout) for value in segment]}}}))

    actions = [
        IncludeLaunchDescription(
            PythonLaunchDescriptionSource(os.path.join(
                get_package_share_directory('ultrabot_bringup'), 'launch', 'stack.launch.py')),
            launch_arguments={
                'backend': 'joints' if gazebo else 'virtual', 'use_sim_time': str(gazebo).lower(),
                'robot_params': robot_params}.items()),
        Node(package='robot_state_publisher', executable='robot_state_publisher',
             parameters=[sim_time, {'robot_description': urdf}], output='log'),
    ]
    if gazebo:
        world = write('.sdf', layouts.world(layout, float(argument('real_time_factor'))))
        server_only = [] if argument('gui') == 'true' else ['-s', '--headless-rendering']
        if 'GZ_PARTITION' not in os.environ:  # two simulations on one machine must not mix
            actions.insert(0, SetEnvironmentVariable('GZ_PARTITION', f'ultrabot_{os.getpid()}'))
        actions += [
            ExecuteProcess(cmd=['gz', 'sim', '-r', *server_only, world], output='log',
                           additional_env=software_rendering() if server_only else {}),
            Node(package='ros_gz_sim', executable='create', output='log', arguments=[
                '-world', 'ultrabot', '-name', 'ultrabot', '-string', urdf,
                '-x', str(x), '-y', str(y), '-z', '0.01', '-Y', str(yaw)]),
            Node(package='ros_gz_bridge', executable='parameter_bridge', name='gazebo_bridge',
                 output='log', parameters=[sim_time, {'config_file': os.path.join(
                     get_package_share_directory('ultrabot_simulation'), 'config', 'bridge.yaml')}]),
        ]
    return actions


def software_rendering():
    """The lidar is rendered. Without a graphics card that takes Mesa's software renderer."""
    env = {'LIBGL_ALWAYS_SOFTWARE': '1'}
    conda = os.path.join(os.environ.get('CONDA_PREFIX', ''), 'share', 'glvnd', 'egl_vendor.d')
    if os.path.isdir(conda):
        env['__EGL_VENDOR_LIBRARY_DIRS'] = conda
    return env


def generate_launch_description():
    return LaunchDescription([
        DeclareLaunchArgument('simulator', default_value='gazebo'),
        DeclareLaunchArgument('world', default_value='clinic'),
        DeclareLaunchArgument('gui', default_value='false'),
        DeclareLaunchArgument('real_time_factor', default_value='1.0'),
        OpaqueFunction(function=setup),
    ])
