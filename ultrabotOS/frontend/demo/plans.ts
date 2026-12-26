import { line, segment, type FloorPlan } from "../src/map/plan";

/** Takes the place of `src/map/plans.ts` in the demonstration. */
export const real: unknown = undefined;

/** Invented floors of a small hospital. They are not copies of a real one. */
export const invented: FloorPlan[] = [
  {
    // A long corridor, which turns past two rooms towards a waiting room and a lift.
    name: "Wards",
    plan: {
      walls: [
        ...line(0, 0, 16, 0, 16, -9.6, 9.6, -9.6, 9.6, -15, 18.6, -15, 18.6, 2.6, 0, 2.6, 0, 0),
        ...line(18.6, 0.6, 23.4, 0.6, 23.4, -9.4, 18.6, -9.4),
        ...line(18.6, -4.4, 23.4, -4.4),
      ],
      doors: [segment(0, 0.7, 0, 1.9), segment(11.8, 0, 13, 0), segment(18.6, -2.5, 18.6, -1.3), segment(18.6, -7.5, 18.6, -6.3), segment(9.6, -13.1, 9.6, -11.5)],
      lifts: [segment(7.4, -13.4, 9.6, -11.2)],
      route: [{ x: 1.2, z: 1.3 }, { x: 17.3, z: 1.3 }, { x: 17.3, z: -12.3 }, { x: 8.5, z: -12.3 }],
      places: [
        { name: "Corridor", x: 2, z: 1.3 },
        { name: "Room 1", x: 21, z: -1.9 },
        { name: "Room 2", x: 21, z: -6.9 },
        { name: "Waiting room", x: 13, z: -12.3 },
        { name: "Lift", x: 8.5, z: -12.3 },
      ],
    },
  },
  {
    // Two corridors that meet, with three rooms around them.
    name: "Consultations",
    plan: {
      walls: [
        ...line(0, 6, 19.4, 6, 19.4, 8.6, 11.3, 8.6, 11.3, 11.6, 14, 11.6, 14, 17, 6, 17, 6, 11.6, 8.7, 11.6, 8.7, 8.6, 0, 8.6, 0, 6),
        ...line(7.4, 6, 7.4, 1.2, 17.8, 1.2, 17.8, 6),
        ...line(12.6, 6, 12.6, 1.2),
        ...line(14, 8.6, 14, 11.6),
        ...line(14, 13.4, 19.4, 13.4, 19.4, 8.6),
      ],
      doors: [segment(9.4, 6, 10.6, 6), segment(14.6, 6, 15.8, 6), segment(15.8, 8.6, 17, 8.6), segment(4.1, 6, 5.7, 6)],
      lifts: [segment(3.8, 3.8, 6, 6)],
      route: [{ x: 10, z: 15.6 }, { x: 10, z: 7.3 }, { x: 17.6, z: 7.3 }, { x: 4.9, z: 7.3 }, { x: 4.9, z: 4.9 }],
      places: [
        { name: "Reception", x: 10, z: 14.6 },
        { name: "Room 3", x: 10, z: 3.6 },
        { name: "Room 4", x: 15.2, z: 3.6 },
        { name: "Room 5", x: 16.4, z: 11 },
        { name: "West corridor", x: 1.4, z: 7.3 },
        { name: "Lift", x: 4.9, z: 4.9 },
      ],
    },
  },
];
