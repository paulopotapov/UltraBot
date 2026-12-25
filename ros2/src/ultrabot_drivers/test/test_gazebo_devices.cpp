// The devices of a robot in Gazebo, with this test in the place of Gazebo.
#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <memory>

#include "ultrabot_drivers/gazebo_devices.hpp"

using ultrabot::DriveFault;

class GazeboDevices : public ::testing::Test
{
protected:
  static void SetUpTestSuite() {rclcpp::init(0, nullptr);}
  static void TearDownTestSuite() {rclcpp::shutdown();}

  void SetUp() override
  {
    node = std::make_shared<rclcpp::Node>("devices");
    drive = std::make_unique<ultrabot::GazeboDrive>(*node, 0.3);
    lidar = std::make_unique<ultrabot::GazeboLidar>(*node);
    imu = std::make_unique<ultrabot::GazeboImu>(*node);
    joints_pub = node->create_publisher<sensor_msgs::msg::JointState>("gazebo/joint_states", 20);
    scan_pub = node->create_publisher<sensor_msgs::msg::LaserScan>("gazebo/scan", 10);
    imu_pub = node->create_publisher<sensor_msgs::msg::Imu>("gazebo/imu", 10);
    left_sub = node->create_subscription<std_msgs::msg::Float64>(
      "gazebo/left_wheel_velocity", 10,
      [this](std_msgs::msg::Float64::ConstSharedPtr m) {left = m->data;});
    right_sub = node->create_subscription<std_msgs::msg::Float64>(
      "gazebo/right_wheel_velocity", 10,
      [this](std_msgs::msg::Float64::ConstSharedPtr m) {right = m->data; ++commands;});
    executor.add_node(node);
  }

  bool spin(double seconds, const std::function<bool()> & until = [] {return false;})
  {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (!until() && std::chrono::steady_clock::now() < end) {
      executor.spin_once(std::chrono::milliseconds(5));
    }
    return until();
  }

  /// Sends a joint state with these wheel speeds until the drive has a new reading.
  bool turn(double left_speed, double right_speed)
  {
    sensor_msgs::msg::JointState message;
    message.name = {"right_wheel_joint", "left_wheel_joint"};  // the order is not ours to choose
    message.position = {2.0, 1.0};
    message.velocity = {right_speed, left_speed};
    updates = 0;
    for (int i = 0; i < 100 && !updates; ++i) {
      joints_pub->publish(message);
      spin(0.05, [this] {return updates > 0 || (!started && drive->hasFeedback());});
      if (!started && drive->hasFeedback()) {
        return true;
      }
    }
    return updates > 0;
  }

  void start()
  {
    ASSERT_TRUE(turn(0.0, 0.0));
    ASSERT_TRUE(drive->initialize("gazebo"));
    drive->registerUpdateCallback([this](int l, int r) {fed_left = l; fed_right = r; ++updates;});
    started = true;
    ASSERT_TRUE(turn(0.0, 0.0));
  }

  std::shared_ptr<rclcpp::Node> node;
  rclcpp::executors::SingleThreadedExecutor executor;
  std::unique_ptr<ultrabot::GazeboDrive> drive;
  std::unique_ptr<ultrabot::GazeboLidar> lidar;
  std::unique_ptr<ultrabot::GazeboImu> imu;
  rclcpp::Publisher<sensor_msgs::msg::JointState>::SharedPtr joints_pub;
  rclcpp::Publisher<sensor_msgs::msg::LaserScan>::SharedPtr scan_pub;
  rclcpp::Publisher<sensor_msgs::msg::Imu>::SharedPtr imu_pub;
  rclcpp::Subscription<std_msgs::msg::Float64>::SharedPtr left_sub, right_sub;
  double left{0.0}, right{0.0};
  int commands{0}, updates{0}, fed_left{0}, fed_right{0};
  bool started{false};
};

TEST_F(GazeboDevices, WithoutGazeboTheDriveDoesNotStart)
{
  EXPECT_FALSE(drive->initialize("gazebo"));
  EXPECT_FALSE(drive->isOperational());
  EXPECT_FALSE(drive->setVelocity(1000, 1000));
}

TEST_F(GazeboDevices, ConvertsCommandsAndFeedback)
{
  start();
  ASSERT_TRUE(drive->setVelocity(60000, -30000));  // 1 and -0.5 turns per second
  EXPECT_TRUE(spin(2.0, [this] {return left > 6.2 && right < -3.1;}));
  EXPECT_NEAR(left, 6.2832, 1e-3);
  EXPECT_NEAR(right, -3.1416, 1e-3);
  ASSERT_TRUE(turn(6.2832, -3.1416));
  EXPECT_NEAR(fed_left, 60000, 1);
  EXPECT_NEAR(fed_right, -30000, 1);
  ultrabot::WheelReading reading;
  ASSERT_TRUE(drive->read(reading));
  EXPECT_EQ(reading.left_angle, 1.0);
  EXPECT_EQ(reading.right_angle, 2.0);
  EXPECT_LT(reading.age, 0.3);
  EXPECT_FALSE(drive->read(reading)) << "the same reading twice";
}

TEST_F(GazeboDevices, SilenceOfGazeboIsALostDrive)
{
  start();
  EXPECT_TRUE(drive->isOperational());
  spin(0.4);
  EXPECT_FALSE(drive->isOperational());
  EXPECT_FALSE(drive->setVelocity(1000, 1000));
}

TEST_F(GazeboDevices, StopStaysUntilInitializedAgain)
{
  start();
  ASSERT_TRUE(drive->setVelocity(60000, 60000));
  ASSERT_TRUE(spin(2.0, [this] {return right > 6.0;}));
  drive->emergencyStop("test");
  EXPECT_TRUE(spin(2.0, [this] {return right == 0.0;}));
  ASSERT_TRUE(turn(0.0, 0.0));
  EXPECT_FALSE(drive->setVelocity(1000, 1000));
  EXPECT_TRUE(drive->initialize("gazebo"));
  EXPECT_TRUE(drive->setVelocity(1000, 1000));
}

TEST_F(GazeboDevices, Faults)
{
  drive->setFault(DriveFault::RefuseInitialize);
  ASSERT_TRUE(turn(0.0, 0.0));
  EXPECT_FALSE(drive->initialize("gazebo"));
  drive->setFault(DriveFault::None);
  start();

  ASSERT_TRUE(drive->setVelocity(60000, 60000));
  drive->setFault(DriveFault::LeftWheelStuck);
  spin(0.1);
  EXPECT_EQ(left, 0.0);
  EXPECT_GT(right, 6.0);

  drive->setFault(DriveFault::None);
  ASSERT_TRUE(turn(6.0, 6.0));
  const int before = fed_left;
  drive->setFault(DriveFault::FrozenEncoder);
  ASSERT_TRUE(turn(0.0, 0.0));
  EXPECT_EQ(fed_left, before);

  drive->setFault(DriveFault::LostConnection);
  spin(0.1);
  EXPECT_EQ(right, 0.0);
  EXPECT_FALSE(drive->isOperational());
  ultrabot::WheelReading reading;
  EXPECT_FALSE(drive->read(reading));
}

TEST_F(GazeboDevices, SensorsGiveEachReadingOnce)
{
  ultrabot::RangeScan scan;
  ultrabot::InertialReading inertia;
  EXPECT_FALSE(lidar->read(scan));
  EXPECT_FALSE(imu->read(inertia));
  sensor_msgs::msg::LaserScan scan_message;
  scan_message.ranges = {1.0F, 2.0F};
  sensor_msgs::msg::Imu imu_message;
  imu_message.angular_velocity.z = 0.3;
  const auto feed = [&] {
      spin(0.1);
      scan_pub->publish(scan_message);
      imu_pub->publish(imu_message);
      spin(0.1);
    };
  bool both = false;
  for (int i = 0; i < 50 && !both; ++i) {
    feed();
    both = lidar->read(scan) && imu->read(inertia);
  }
  ASSERT_TRUE(both);
  EXPECT_EQ(scan.ranges.size(), 2U);
  EXPECT_EQ(inertia.yaw_rate, 0.3);
  EXPECT_FALSE(lidar->read(scan));
  EXPECT_FALSE(imu->read(inertia));
  lidar->setAvailable(false);
  imu->setAvailable(false);
  feed();
  EXPECT_FALSE(lidar->read(scan));
  EXPECT_FALSE(imu->read(inertia));
}
