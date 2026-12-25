"""The robot in an invented building, with the whole safety chain of agv-platform.

    ros2 launch ultrabot_simulation simulation.launch.py [simulator:=virtual] [world:=corridor]

simulator  gazebo: physics, lidar and IMU of Gazebo Harmonic (Jazzy only)
           virtual: ultrabot_drivers alone. No physics, no simulator, the robot goes through walls
world      a file of worlds/: clinic, corridor, or clinic_changed with a trolley and a closed door
gui        true shows the window of Gazebo
driver_tf  false when something else says where base_link is, as in ultrabot_localization
keystore, drive_fault_at_start  as in virtual_robot.launch.py

The supervisor holds the robot until somebody calls /operator/reset.
"""
import os

import xacro
import yaml
from ament_index_python.packages import get_package_share_directory
from launch import LaunchDescription
from launch.actions import (DeclareLaunchArgument, ExecuteProcess, OpaqueFunction,
                            SetEnvironmentVariable)
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node
from ultrabot_bringup.chain import ARGUMENTS, Chain
from ultrabot_simulation import layout as layouts


def setup(context):
    simulator = LaunchConfiguration('simulator').perform(context)
    layout = layouts.load(LaunchConfiguration('world').perform(context))
    share = get_package_share_directory('ultrabot_description')
    with open(os.path.join(share, 'config', 'geometry.yaml')) as file:
        geometry = {name: entry['value'] for name, entry in yaml.safe_load(file).items()}
    urdf = xacro.process_file(os.path.join(share, 'urdf', 'ultrabot.urdf.xacro'),
                              mappings={'gazebo': str(simulator == 'gazebo').lower()}).toxml()
    chain = Chain(context)
    parameters = dict(zip(('start_x', 'start_y', 'start_yaw'), map(float, layout['start'])))
    parameters['publish_tf'] = LaunchConfiguration('driver_tf').perform(context) == 'true'
    actions = [chain.node('robot_state_publisher', 'robot_state_publisher', 'description',
                          parameters=[{'robot_description': urdf}])]
    if simulator == 'virtual':
        parameters.update({name: geometry[name] for name in (
            'wheel_separation', 'wheel_diameter', 'lidar_x', 'lidar_samples', 'lidar_range_min',
            'lidar_range_max', 'lidar_noise')})
        parameters['walls'] = [value for line in layouts.segments(layout, geometry['lidar_z'])
                               for value in line]
        return actions + chain.start('virtual_robot', parameters)
    if simulator != 'gazebo':
        raise RuntimeError('simulator must be gazebo or virtual')

    world = os.path.join(chain.folder, 'world.sdf')
    with open(world, 'w') as file:
        file.write(layouts.world(layout))
    gui = LaunchConfiguration('gui').perform(context) == 'true'
    x, y, yaw = layout['start']
    if 'GZ_PARTITION' not in os.environ:  # two simulations on one machine must not mix
        actions.insert(0, SetEnvironmentVariable('GZ_PARTITION', f'ultrabot_{os.getpid()}'))
    return actions + [
        ExecuteProcess(name='gazebo', cmd=['gz', 'sim', '-r', *([] if gui else ['-s', '--headless-rendering']), world],
                       output='log', additional_env={} if gui else software_rendering()),
        Node(name='spawn', package='ros_gz_sim', executable='create', output='log', arguments=[
            '-world', 'ultrabot', '-name', 'ultrabot', '-string', urdf,
            '-x', str(x), '-y', str(y), '-z', '0.01', '-Y', str(yaw)]),
        chain.node('ros_gz_bridge', 'parameter_bridge', 'gazebo_bridge', name='gazebo_bridge',
                   parameters=[{'config_file': os.path.join(
                       get_package_share_directory('ultrabot_simulation'), 'config', 'bridge.yaml')}]),
    ] + chain.start('gazebo_robot', parameters)


def software_rendering():
    """The lidar is rendered. Without a graphics card that takes Mesa's software renderer."""
    env = {'LIBGL_ALWAYS_SOFTWARE': '1'}
    conda = os.path.join(os.environ.get('CONDA_PREFIX', ''), 'share', 'glvnd', 'egl_vendor.d')
    if os.path.isdir(conda):
        env['__EGL_VENDOR_LIBRARY_DIRS'] = conda
    return env


def generate_launch_description():
    return LaunchDescription([
        *ARGUMENTS,
        DeclareLaunchArgument('simulator', default_value='gazebo'),
        DeclareLaunchArgument('world', default_value='clinic'),
        DeclareLaunchArgument('gui', default_value='false'),
        DeclareLaunchArgument('driver_tf', default_value='true'),
        OpaqueFunction(function=setup),
    ])
